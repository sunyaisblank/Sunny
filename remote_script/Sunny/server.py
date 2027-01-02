"""
TCP server using length-prefixed JSON framing.

Wire protocol:
    [4 bytes big-endian uint32: payload length] [UTF-8 JSON payload]

The server admits one active client (the Sunny C++ orchestrator).
Additional clients receive a versioned busy frame and are closed without
dispatching or queueing a request. Closing the active client releases admission.
Each request is dispatched to the handler callback and the response
is sent back with the same framing. The connection persists between
requests for as long as the client keeps it open; only a frame left
incomplete is subject to a timeout.
"""

from __future__ import annotations

import errno
import json
import logging
import math
import select
import socket
import struct
import threading
import time
from collections.abc import Callable

from .handler import BRIDGE_PROTOCOL_VERSION
from .native_control import PeerControl, current_peer, peer_scope

logger = logging.getLogger("sunny.remote_script.server")

HEADER_SIZE = 4  # bytes for uint32 big-endian length prefix
# Must match SUNNY_BRIDGE_MAX_WIRE_PAYLOAD in the native transport.
MAX_PAYLOAD = 16 * 1024 * 1024
# A client that stops sending part-way through a frame has desynchronised the
# stream, so an incomplete frame is abandoned after this long without
# progress. Waiting between frames is the normal state of the persistent link
# (the user may pause for any length of time) and has no deadline.
PARTIAL_FRAME_TIMEOUT_SECONDS = 30.0
# Total time the accept thread spends on one declined client, reply and drain.
BUSY_RESPONSE_TIMEOUT_SECONDS = 0.25
BUSY_ERROR = "bridge_busy: Sunny accepts one active client; close the existing client and retry"
# An idle receive wakes at this interval to re-check shutdown. Shutting the
# socket down from another thread wakes it at once where the platform allows;
# the interval bounds the wait where it does not.
IDLE_WAKE_SECONDS = 1.0
# On Windows SO_REUSEADDR would let a second process take an address that is in
# use. Elsewhere it only allows a restart to rebind past closing connections.
SINGLE_LISTENER_OPTION = getattr(socket, "SO_EXCLUSIVEADDRUSE", socket.SO_REUSEADDR)
# Windows answers EACCES for an address another socket shares or it reserves.
ADDRESS_TAKEN = {errno.EADDRINUSE} | (
    {errno.EACCES} if hasattr(socket, "SO_EXCLUSIVEADDRUSE") else set()
)
# With no idle deadline, TCP keepalive is what eventually releases a client
# that vanished without closing (a half-open connection), so that the
# single-client server can accept its replacement.
_KEEPALIVE_OPTIONS = (
    ("TCP_KEEPIDLE", 60),  # Linux, Windows
    ("TCP_KEEPALIVE", 60),  # macOS spelling of the idle interval
    ("TCP_KEEPINTVL", 10),
    ("TCP_KEEPCNT", 6),
)


def request_identity(request: object) -> str:
    """Name one request in a log line or an error, with the tokens that retrieve its outcome."""
    if not isinstance(request, dict):
        return "malformed request"
    operation = "{} {} {}".format(request.get("type"), request.get("path"), request.get("name"))
    args = request.get("args", [])
    if isinstance(args, list) and args and isinstance(args[0], dict):
        for key in ("operation_id", "scope_id", "workflow_id"):
            token = args[0].get(key)
            if (
                type(token) is str
                and len(token) == 32
                and all(c in "0123456789abcdef" for c in token)
            ):
                operation += f" {key}={token}"
    return operation


def _versioned_response(response: object) -> dict:
    """Validate and version the exact response envelope emitted on the wire."""
    if not isinstance(response, dict):
        response = {"success": False, "error": "Handler response must be an object"}
    elif set(response) - {"success", "value", "error"}:
        response = {"success": False, "error": "Handler response contains unknown fields"}
    elif not isinstance(response.get("success"), bool):
        response = {"success": False, "error": "Handler response requires boolean success"}
    elif response["success"] and "error" in response:
        response = {"success": False, "error": "Successful handler response contained an error"}
    elif not response["success"] and (
        not isinstance(response.get("error"), str) or "value" in response
    ):
        response = {"success": False, "error": "Failed handler response requires only an error"}
    result = dict(response)
    result["bridge_protocol_version"] = BRIDGE_PROTOCOL_VERSION
    return result


# Longest pause of Live's main thread per tick while the socket worker is runnable.
INTERPRETER_SHARE_SECONDS = 0.01
# Longest wait for the reply to leave and the same client's next request to arrive.
FOLLOW_UP_SECONDS = 0.02
# The same limit within a workflow, whose client first writes a durable record of a few MB.
WORKFLOW_FOLLOW_UP_SECONDS = 0.04


class TcpServer:
    """Single-client TCP server; a surface reload creates a fresh instance."""

    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 9001,
        handler: Callable[[dict], dict] | None = None,
        partial_frame_timeout: float = PARTIAL_FRAME_TIMEOUT_SECONDS,
    ) -> None:
        if not math.isfinite(partial_frame_timeout) or partial_frame_timeout <= 0:
            raise ValueError("partial_frame_timeout must be a positive number of seconds")
        self._host = host
        self._partial_frame_timeout = partial_frame_timeout
        self._port = port
        self._handler = handler
        self._server_socket: socket.socket | None = None
        self._client_socket: socket.socket | None = None
        self._client_thread: threading.Thread | None = None
        self._request_in_progress = False
        self._awaiting_frame = False
        self._started = False
        self._lock = threading.Lock()
        self._ready = threading.Event()
        self._stop_requested = threading.Event()

    @property
    def is_running(self) -> bool:
        """Return whether the listening socket is ready."""
        return self._ready.is_set()

    @property
    def bound_port(self) -> int:
        """Return the bound port, including an OS-assigned ephemeral port."""
        with self._lock:
            if self._server_socket is None:
                raise RuntimeError("TCP server is not listening")
            return int(self._server_socket.getsockname()[1])

    def serve_forever(self) -> None:
        """Block and serve connections until shutdown() is called."""
        with self._lock:
            if self._started or self._stop_requested.is_set():
                return
            self._started = True
        try:
            with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server_socket:
                server_socket.setsockopt(socket.SOL_SOCKET, SINGLE_LISTENER_OPTION, 1)
                server_socket.settimeout(1.0)  # Allow periodic shutdown checks
                try:
                    server_socket.bind((self._host, self._port))
                    server_socket.listen(1)
                except OSError as error:
                    self._log_refused_listener(error)
                    return
                with self._lock:
                    if self._stop_requested.is_set():
                        return
                    self._server_socket = server_socket
                    bound_port = int(server_socket.getsockname()[1])
                    self._ready.set()

                logger.info("Sunny TCP server listening on %s:%d", self._host, bound_port)

                while not self._stop_requested.is_set():
                    try:
                        client, addr = server_socket.accept()
                    except socket.timeout:
                        continue
                    except OSError:
                        break

                    with self._lock:
                        stopped = self._stop_requested.is_set()
                        busy = self._client_socket is not None
                        if not stopped and not busy:
                            self._client_socket = client
                            worker = threading.Thread(
                                target=self._serve_client,
                                args=(client, addr),
                                name="Sunny TCP active client",
                                daemon=True,
                            )
                            self._client_thread = worker
                    if stopped:
                        client.close()
                        break
                    if busy:
                        with client:
                            try:
                                deadline = time.monotonic() + BUSY_RESPONSE_TIMEOUT_SECONDS
                                client.settimeout(BUSY_RESPONSE_TIMEOUT_SECONDS)
                                payload = json.dumps(
                                    _versioned_response({"success": False, "error": BUSY_ERROR})
                                ).encode("utf-8")
                                client.sendall(struct.pack(">I", len(payload)) + payload)
                                self._drain_rejected(client, deadline)
                            except OSError:
                                pass
                        continue
                    try:
                        worker.start()
                    except RuntimeError:
                        client.close()
                        with self._lock:
                            self._client_socket = None
                            self._client_thread = None
                        logger.exception("Could not start the native client worker")
        finally:
            self._ready.clear()
            with self._lock:
                self._stop_requested.set()
                self._server_socket = None
                if self._client_socket and not self._request_in_progress:
                    self._close_socket(self._client_socket)
                worker = self._client_thread
            # An already accepted request retains its definite response across
            # shutdown. Idle/partial receives are interrupted by shutdown().
            if worker is not None:
                worker.join()

    def share_interpreter(
        self, queued: Callable[[], bool], follow_up: bool = False, workflow: bool = False
    ) -> None:
        """Let the socket worker run during one tick of Live's main thread.

        Live keeps the interpreter lock between its ticks, so each blocking
        socket step would otherwise wait for another tick. Sleeping releases the
        lock. This returns at once without a client or received data, as soon as
        the worker has queued work for the main thread, and after the budget.
        After a served request it also waits, within a second budget, for the
        client's follow-up.
        """
        deadline = time.monotonic() + (
            WORKFLOW_FOLLOW_UP_SECONDS
            if workflow
            else FOLLOW_UP_SECONDS
            if follow_up
            else INTERPRETER_SHARE_SECONDS
        )
        while not self._stop_requested.is_set() and not queued():
            client = self._client_socket
            if client is None:
                return
            if self._awaiting_frame:
                try:
                    readable, _, _ = select.select([client], [], [], 0)
                except (OSError, ValueError):
                    return  # The worker closed this socket.
                if not readable and self._awaiting_frame and not follow_up:
                    return
            if time.monotonic() >= deadline:
                return
            time.sleep(0.001)

    def _log_refused_listener(self, error: OSError) -> None:
        """Say in Live's log why this Sunny accepts no connections."""
        if error.errno in ADDRESS_TAKEN:
            advice = (
                "Another program or a second Sunny Remote Script uses or reserves this address. "
                "Close it, or configure another port, then reload this Remote Script"
            )
        else:
            advice = "Correct the configured bridge address, then reload this Remote Script"
        logger.error(
            "Sunny is NOT listening on %s:%d: %s. %s", self._host, self._port, error, advice
        )

    def _serve_client(self, client: socket.socket, addr: tuple) -> None:
        """Own the only request worker while the listener rejects other clients."""
        logger.info("Client connected from %s", addr)
        peer = None
        try:
            peer = PeerControl(client)
            with peer_scope(peer):
                self._handle_client(client)
        except ConnectionError as error:
            # The client ended, even if a request still ran; its journal keeps the outcome.
            logger.warning("Client connection lost: %s", error)
        except Exception:
            if not self._stop_requested.is_set():
                logger.exception("Client request failed")
        finally:
            if peer is not None:
                peer.close()
            # Free admission before the close is visible, so a client that
            # reconnects on EOF is not declined as busy.
            with self._lock:
                if self._client_socket is client:
                    self._client_socket = None
            client.close()
            logger.info("Client disconnected")

    def shutdown(self) -> None:
        """Stop receiving work, allowing an accepted request to finish its response."""
        with self._lock:
            self._stop_requested.set()
            self._ready.clear()
            if self._server_socket:
                self._close_socket(self._server_socket)
            if self._client_socket and not self._request_in_progress:
                self._close_socket(self._client_socket)

    def _drain_rejected(self, client: socket.socket, deadline: float) -> None:
        """Let a declined client read its reply before the connection closes.

        Closing with unread request bytes resets the connection, and Windows then
        discards the busy frame the client has not read yet. A client that keeps
        sending is dropped after one maximum frame. Shutdown ends the drain at the
        next receive, and no later than the deadline.
        """
        client.shutdown(socket.SHUT_WR)
        unread = HEADER_SIZE + MAX_PAYLOAD
        while unread > 0 and not self._stop_requested.is_set():
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return
            client.settimeout(remaining)
            received = len(client.recv(65536))
            if not received:
                return
            unread -= received

    @staticmethod
    def _close_socket(sock: socket.socket) -> None:
        # close alone need not interrupt a receive blocked in another thread.
        try:
            sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        sock.close()

    def _handle_client(self, client: socket.socket) -> None:
        """Process requests from a single client until disconnect."""
        self._enable_keepalive(client)

        while not self._stop_requested.is_set():
            # Read length-prefixed frame
            request_data = self._recv_frame(client)
            if request_data is None:
                break  # Client disconnected

            # Receiving and dispatching have distinct shutdown boundaries. A
            # complete frame can arrive while shutdown wakes the receiver.
            with self._lock:
                if self._stop_requested.is_set():
                    break
                self._request_in_progress = True

            try:
                self._dispatch_frame(client, request_data)
            finally:
                with self._lock:
                    self._request_in_progress = False

    def _dispatch_frame(self, client: socket.socket, request_data: str) -> None:
        """Dispatch an accepted frame and finish its definite response."""

        # Parse JSON
        try:
            request = json.loads(request_data)
        except json.JSONDecodeError as e:
            response = {
                "bridge_protocol_version": BRIDGE_PROTOCOL_VERSION,
                "success": False,
                "error": f"Invalid JSON: {e}",
            }
            self._send_frame(client, json.dumps(response))
            return

        peer = current_peer()
        if peer is not None:
            peer.phase("native")
        # Dispatch to handler
        if self._handler:
            try:
                response = self._handler(request)
            except Exception as exc:
                response = {"success": False, "error": str(exc)}
        else:
            response = {"success": False, "error": "No handler registered"}

        response = _versioned_response(response)

        # Send response
        if peer is not None:
            peer.phase("responding")
        data = json.dumps(response)
        size = len(data.encode("utf-8"))
        if size > MAX_PAYLOAD:
            # Closing the connection instead would hide the reason from the client.
            error = (
                f"The reply to {request_identity(request)} has {size} bytes; "
                f"the bridge sends at most {MAX_PAYLOAD}"
            )
            logger.error("%s", error)
            data = json.dumps(_versioned_response({"success": False, "error": error}))
        self._send_frame(client, data)
        if peer is not None:
            peer.phase("receiving")

    @staticmethod
    def _enable_keepalive(client: socket.socket) -> None:
        """Let the kernel detect a client that disappeared without closing."""
        try:
            client.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
        except OSError:
            return
        for name, value in _KEEPALIVE_OPTIONS:
            option = getattr(socket, name, None)
            if option is None:
                continue
            try:
                client.setsockopt(socket.IPPROTO_TCP, option, value)
            except OSError:
                # The platform default keepalive schedule still applies.
                pass

    def _await_frame_start(self, client: socket.socket) -> bytes | None:
        """Wait, without a deadline, for the first byte of the next frame.

        Returns None on disconnect or once shutdown has been requested.
        """
        client.settimeout(IDLE_WAKE_SECONDS)
        while not self._stop_requested.is_set():
            self._awaiting_frame = True
            try:
                first = client.recv(1)
            except socket.timeout as exc:
                # A per-receive wake has no errno; kernel keepalive's
                # ETIMEDOUT means the owned peer is dead and releases admission.
                if exc.errno is not None:
                    return None
                continue
            except (ConnectionResetError, ConnectionAbortedError):
                # Windows reports a peer that left during a long Live call as aborted.
                return None
            finally:
                self._awaiting_frame = False
            return first or None
        return None

    def _recv_frame(self, client: socket.socket) -> str | None:
        """Read one length-prefixed frame. Returns None on disconnect."""
        first = self._await_frame_start(client)
        if first is None:
            return None
        # One partial-frame deadline spans header and payload, so a byte trickle
        # cannot retain admission by refreshing per-recv timeout values.
        deadline = time.monotonic() + self._partial_frame_timeout
        rest = self._recv_exact(client, HEADER_SIZE - 1, deadline)
        if rest is None:
            return None
        header = first + rest

        length = struct.unpack(">I", header)[0]
        if length > MAX_PAYLOAD:
            raise ValueError(f"Payload too large: {length}")

        payload = self._recv_exact(client, length, deadline)
        if payload is None:
            return None

        return payload.decode("utf-8")

    def _send_frame(self, client: socket.socket, data: str) -> None:
        """Send one length-prefixed frame."""
        payload = data.encode("utf-8")
        if len(payload) > MAX_PAYLOAD:
            raise ValueError(f"Response payload too large: {len(payload)}")
        header = struct.pack(">I", len(payload))
        # The scheduler/Live call has its own lifecycle. Bound only the socket
        # response write here, independently of time spent executing that call.
        client.settimeout(self._partial_frame_timeout)
        client.sendall(header + payload)

    @staticmethod
    def _recv_exact(sock: socket.socket, n: int, deadline: float) -> bytes | None:
        """Read exactly n bytes. Returns None on disconnect."""
        buf = bytearray()
        while len(buf) < n:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            sock.settimeout(remaining)
            try:
                chunk = sock.recv(n - len(buf))
            except (socket.timeout, ConnectionResetError, ConnectionAbortedError):
                return None
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf)
