"""Literal busy admission, single-client ownership and finite native framing."""

from __future__ import annotations

import errno
import importlib.util
import json
import logging
import os
import socket
import struct
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path
from types import ModuleType

import pytest
from Sunny.native_control import PeerControl
from Sunny.server import TcpServer


def send(client, value):
    """Write one independent literal length-prefixed request."""
    payload = json.dumps(value).encode("utf-8")
    client.sendall(struct.pack(">I", len(payload)) + payload)


def receive(client):
    """Read one complete frame without sharing native framing helpers."""

    def exact(size):
        result = b""
        while len(result) < size:
            part = client.recv(size - len(result))
            assert part, "Incomplete literal frame"
            result += part
        return result

    return json.loads(exact(struct.unpack(">I", exact(4))[0]))


@contextmanager
def running(handler, timeout=0.15):
    """Start and completely join the listener and its exclusively owned worker."""
    server = TcpServer(host="127.0.0.1", port=0, handler=handler, partial_frame_timeout=timeout)
    thread = threading.Thread(target=server.serve_forever)
    thread.start()
    assert server._ready.wait(1)
    try:
        yield server
    finally:
        server.shutdown()
        thread.join(2)
        assert not thread.is_alive()
        if server._client_thread is not None:
            assert not server._client_thread.is_alive()


def released(server, admitted=None):
    """Wait finitely for the actual receiver to release its client slot.

    With ``admitted``, wait only for that admission to end: clients that keep
    connecting are legitimately admitted as soon as the owner leaves.
    """
    deadline = time.monotonic() + 1
    while (held := server._client_socket) is not None and (admitted is None or held is admitted):
        assert time.monotonic() < deadline, "Dead client retained native admission"
        time.sleep(0.005)


def answer(request):
    """Echo the request so the serving listener is known."""
    return {"success": True, "value": request["value"]}


def test_second_listener_is_refused_with_a_diagnostic_and_the_first_keeps_serving(caplog):
    """An address in use has one Sunny listener; the other says so and serves nothing."""
    with running(answer) as first:
        port = first.bound_port
        second = TcpServer(host="127.0.0.1", port=port, handler=lambda _: pytest.fail("Served"))
        thread = threading.Thread(target=second.serve_forever)
        with caplog.at_level(logging.ERROR, logger="sunny.remote_script.server"):
            thread.start()
            thread.join(1)
        listening = second.is_running
        second.shutdown()
        thread.join(2)
        assert not thread.is_alive() and not listening
        (record,) = [entry for entry in caplog.records if entry.levelno == logging.ERROR]
        message = record.getMessage()
        assert f"NOT listening on 127.0.0.1:{port}" in message
        assert "second Sunny Remote Script" in message and "configure another port" in message
        for value in range(3):
            with socket.create_connection(("127.0.0.1", port), 1) as client:
                client.settimeout(1)
                send(client, {"value": value})
                assert receive(client)["value"] == value
            released(first)


@pytest.mark.parametrize("closes_first", ["client", "server"])
def test_restart_rebinds_the_same_address_at_once_after_a_client_connection(closes_first):
    """Reloading the Remote Script does not wait for closed connections to expire."""
    first = TcpServer(host="127.0.0.1", port=0, handler=answer)
    thread = threading.Thread(target=first.serve_forever)
    thread.start()
    assert first._ready.wait(1)
    port = first.bound_port
    client = socket.create_connection(("127.0.0.1", port), 1)
    client.settimeout(1)
    send(client, {"value": 1})
    assert receive(client)["value"] == 1
    if closes_first == "client":
        client.close()
        released(first)
    first.shutdown()
    second = TcpServer(host="127.0.0.1", port=port, handler=answer)
    replacement = threading.Thread(target=second.serve_forever)
    replacement.start()
    try:
        assert second._ready.wait(1), "Restart did not rebind"
        with socket.create_connection(("127.0.0.1", port), 1) as again:
            again.settimeout(1)
            send(again, {"value": 2})
            assert receive(again)["value"] == 2
    finally:
        client.close()
        second.shutdown()
        replacement.join(2)
        thread.join(2)
        assert not replacement.is_alive() and not thread.is_alive()


def test_host_probe_refuses_an_address_in_use_and_rebinds_after_it_stops(monkeypatch):
    """The diagnostic surface has one listener for each address as well."""

    class ControlSurface:
        def __init__(self, messages):
            self.messages = messages

        def log_message(self, message):
            self.messages.append(message)

        def disconnect(self):
            pass

    controls = ModuleType("_Framework.ControlSurface")
    controls.ControlSurface = ControlSurface
    monkeypatch.setitem(sys.modules, "_Framework", ModuleType("_Framework"))
    monkeypatch.setitem(sys.modules, "_Framework.ControlSurface", controls)
    monkeypatch.setitem(sys.modules, "Live", ModuleType("Live"))
    source = Path(__file__).resolve().parents[2] / "tools/live_qualification/SunnyHostProbe"
    spec = importlib.util.spec_from_file_location("probe_listener_witness", source / "probe.py")
    probe = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(probe)
    with socket.socket() as chosen:
        chosen.bind(("127.0.0.1", 0))
        port = chosen.getsockname()[1]
    monkeypatch.setenv("SUNNY_PROBE_PORT", str(port))
    first, refused = probe.HostProbe([]), []
    try:
        with pytest.raises(OSError):
            probe.HostProbe(refused)
        assert len(refused) == 1 and f"NOT listening on 127.0.0.1:{port}" in refused[0]
    finally:
        first.disconnect()
    if os.name != "nt":
        first._worker.join(3)  # A POSIX accept holds the closed listener for its one-second poll.
    replacement = probe.HostProbe([])
    replacement.disconnect()


@pytest.mark.parametrize("in_progress", [False, True])
def test_second_clients_receive_literal_busy_without_dispatch_or_later_queue(in_progress):
    """Busy clients receive a definite rejection while the owner's request remains intact."""
    calls, begun, release = [], threading.Event(), threading.Event()

    def handler(request):
        calls.append(request)
        begun.set()
        if in_progress and request == {"owner": 1}:
            assert release.wait(2)
        return {"success": True, "value": request}

    with running(handler) as server:
        try:
            with socket.create_connection(("127.0.0.1", server.bound_port), 1) as owner:
                send(owner, {"owner": 1})
                assert begun.wait(1)
                if not in_progress:
                    assert receive(owner)["value"] == {"owner": 1}
                for index in range(3):
                    with socket.create_connection(("127.0.0.1", server.bound_port), 1) as extra:
                        send(extra, {"forbidden": index})
                        started = time.monotonic()
                        assert receive(extra) == {
                            "bridge_protocol_version": 47,
                            "success": False,
                            "error": (
                                "bridge_busy: Sunny accepts one active client; "
                                "close the existing client and retry"
                            ),
                        }
                        assert time.monotonic() - started < 0.5
                        try:
                            assert extra.recv(1) == b""
                        except ConnectionResetError:
                            pass
                release.set()
                if in_progress:
                    assert receive(owner)["value"] == {"owner": 1}
                send(owner, {"owner": 2})
                assert receive(owner)["value"] == {"owner": 2}
            released(server)
            with socket.create_connection(("127.0.0.1", server.bound_port), 1) as replacement:
                send(replacement, {"replacement": 1})
                assert receive(replacement)["value"] == {"replacement": 1}
            assert calls == [{"owner": 1}, {"owner": 2}, {"replacement": 1}]
        finally:
            release.set()


def test_abrupt_dead_client_releases_admission_for_explicit_replacement():
    """A real TCP reset releases ownership without a timed idle eviction."""
    calls = []
    with running(lambda request: calls.append(request) or {"success": True}) as server:
        owner = socket.create_connection(("127.0.0.1", server.bound_port), 1)
        send(owner, {"owner": 1})
        assert receive(owner)["success"]
        owner.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
        owner.close()
        released(server)
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as replacement:
            send(replacement, {"replacement": 1})
            assert receive(replacement)["success"]
        assert calls == [{"owner": 1}, {"replacement": 1}]


@pytest.mark.parametrize("prefix", [b"\x00", struct.pack(">I", 100) + b"{"])
def test_byte_trickle_cannot_extend_whole_partial_frame_deadline(prefix):
    """Header and payload trickles share one deadline and never reach the handler."""
    calls = []
    with running(lambda request: calls.append(request) or {"success": True}, 0.12) as server:
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as owner:
            started = time.monotonic()
            owner.sendall(prefix)
            time.sleep(0.07)
            owner.sendall(b"\x00")
            assert owner.recv(1) == b""
            assert time.monotonic() - started < 0.22
        released(server)
        assert calls == []
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as replacement:
            send(replacement, {"replacement": 1})
            assert receive(replacement)["success"]


def test_idle_owner_remains_usable_past_partial_frame_deadline_and_rejects_extra_client():
    """Normal user pauses preserve the owner while newly connecting clients are declined."""
    with running(lambda request: {"success": True, "value": request}, 0.05) as server:
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as owner:
            send(owner, {"first": 1})
            assert receive(owner)["value"] == {"first": 1}
            time.sleep(0.15)
            with socket.create_connection(("127.0.0.1", server.bound_port), 1) as extra:
                assert receive(extra)["success"] is False
            send(owner, {"second": 2})
            assert receive(owner)["value"] == {"second": 2}


def test_client_reconnecting_on_eof_is_not_declined_for_its_own_old_connection(monkeypatch):
    """Admission is released before a dropped client can observe the close."""
    close = PeerControl.close

    def slow_close(peer):
        time.sleep(0.2)
        close(peer)

    monkeypatch.setattr(PeerControl, "close", slow_close)
    with running(lambda request: {"success": True}, 0.05) as server:
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as stalled:
            stalled.sendall(b"\0\0")
            assert stalled.recv(1) == b""
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as replacement:
            send(replacement, {})
            assert receive(replacement)["success"] is True


def test_hostile_declined_clients_cannot_starve_the_owner_admission_or_shutdown():
    """Flooding and silent extras each cost the listener one bounded drain."""
    stop = threading.Event()
    with running(lambda request: {"success": True, "value": request}) as server:
        address = ("127.0.0.1", server.bound_port)

        def hostile(flood):
            while not stop.is_set():
                try:
                    with socket.create_connection(address, 0.5) as extra:
                        extra.settimeout(0.5)
                        while flood and not stop.is_set():
                            extra.sendall(b"x" * 65536)
                        stop.wait(0.5)
                except OSError:
                    stop.wait(0.01)

        clients = [
            threading.Thread(target=hostile, args=(index % 2 == 0,), daemon=True)
            for index in range(4)
        ]
        try:
            with socket.create_connection(address, 1) as owner:
                owner.settimeout(1)
                send(owner, 0)
                assert receive(owner)["value"] == 0
                admitted = server._client_socket
                assert admitted is not None
                for client in clients:
                    client.start()
                slowest, finish, count = 0.0, time.monotonic() + 1.5, 0
                while time.monotonic() < finish:
                    count += 1
                    started = time.monotonic()
                    send(owner, count)
                    assert receive(owner)["value"] == count
                    slowest = max(slowest, time.monotonic() - started)
                # One drain lasts 0.25 s. The owner never waits for even one.
                assert slowest < 0.25
            # The extras still connect, so one may hold the slot already.
            released(server, admitted)
            started = time.monotonic()
            server.shutdown()
            assert time.monotonic() - started < 0.1
            deadline = started + 0.25 + 0.25  # One drain, then scheduling allowance.
            while server._started and server._server_socket is not None:
                assert time.monotonic() < deadline, "A declined client delayed shutdown"
                time.sleep(0.005)
        finally:
            stop.set()
            for client in clients:
                if client.ident is not None:
                    client.join(2)


def test_one_silent_declined_client_holds_the_listener_only_for_the_stated_bound():
    """A client that neither reads nor closes delays the next accept by one deadline."""
    with running(lambda request: {"success": True}) as server:
        address = ("127.0.0.1", server.bound_port)
        with socket.create_connection(address, 1) as owner:
            send(owner, {})
            assert receive(owner)["success"]
            with (
                socket.create_connection(address, 1) as silent,
                socket.create_connection(address, 1) as following,
            ):
                started = time.monotonic()
                assert receive(following)["success"] is False
                assert time.monotonic() - started < 0.25 + 0.15
                assert receive(silent)["success"] is False


def test_listener_failure_closes_idle_worker_without_leaving_a_receiver_alive():
    """An actual listener failure releases the idle worker even without explicit shutdown."""
    with running(lambda request: {"success": True}) as server:
        with socket.create_connection(("127.0.0.1", server.bound_port), 1) as owner:
            send(owner, {})
            assert receive(owner)["success"]
            if os.name == "nt":  # Winsock cannot shut down an unconnected listener.
                server._server_socket.close()
            else:
                server._server_socket.shutdown(socket.SHUT_RDWR)
            worker = server._client_thread
            worker.join(1)
            assert not worker.is_alive()
            assert owner.recv(1) == b""


@pytest.mark.parametrize("error", [ConnectionResetError, ConnectionAbortedError])
def test_a_client_that_left_during_a_live_call_is_a_disconnect_not_an_error(error):
    """Windows reports WSAECONNABORTED once the reply to a departed client has failed."""

    class Departed:
        def settimeout(self, timeout):
            assert timeout > 0

        def recv(self, size):
            raise error(errno.ECONNABORTED, "An established connection was aborted")

    server = TcpServer(port=0)
    assert server._recv_frame(Departed()) is None
    assert server._recv_exact(Departed(), 3, time.monotonic() + 1) is None


@pytest.mark.parametrize("kernel_failure", [False, True])
def test_idle_wake_timeout_is_distinct_from_kernel_dead_peer_timeout(kernel_failure):
    """The same Python exception class represents an idle wake and a terminal kernel timeout."""
    server = TcpServer(port=0)

    class SocketBoundary:
        calls = 0

        def settimeout(self, timeout):
            assert timeout == 1.0

        def recv(self, size):
            assert size == 1
            self.calls += 1
            if self.calls == 1:
                if kernel_failure:
                    raise TimeoutError(errno.ETIMEDOUT, "Connection timed out")
                raise TimeoutError("timed out")
            return b"x"

    client = SocketBoundary()
    assert server._await_frame_start(client) == (None if kernel_failure else b"x")
    assert client.calls == (1 if kernel_failure else 2)


def test_a_client_that_ends_during_its_request_leaves_one_warning(caplog):
    """A killed client is a normal event; the journal keeps the outcome of its request."""

    def leave(request):
        linger = struct.pack("hh" if os.name == "nt" else "ii", 1, 0)
        client.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, linger)
        client.close()
        return {"success": True, "value": "x" * 4_000_000}

    def warnings():
        return [entry for entry in caplog.records if entry.levelno >= logging.WARNING]

    with running(leave) as server:
        client = socket.create_connection(server._server_socket.getsockname())
        with caplog.at_level(logging.WARNING, logger="sunny.remote_script.server"):
            send(client, {"value": 1})
            deadline = time.monotonic() + 2
            while not warnings() and time.monotonic() < deadline:
                time.sleep(0.005)
            released(server)
    (record,) = warnings()
    assert record.levelno == logging.WARNING and record.exc_info is None
    assert "Client connection lost" in record.getMessage()
