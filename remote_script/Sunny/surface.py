"""
Sunny control surface — main entry point for Ableton integration.

Inherits from ControlSurface and manages the TCP server lifecycle.
The server runs in a background thread; incoming commands are queued
and executed on the main thread via schedule_message to avoid
threading issues with the LOM API.
"""

from __future__ import annotations

import logging
import os
import threading
import time
from collections.abc import Callable, Generator
from typing import TYPE_CHECKING

try:
    from _Framework.ControlSurface import ControlSurface
except ImportError as framework_error:
    try:
        import Live as _live_runtime  # noqa: F401
    except ImportError:
        # Test-only fallback. If the Live module exists, an incompatible
        # Control Surface framework must fail instead of running LOM work on
        # the socket thread through this synchronous scheduler.
        class ControlSurface:  # type: ignore[no-redef]
            def __init__(self, c_instance=None):
                self._c_instance = c_instance

            def log_message(self, msg):
                logging.info(msg)

            def schedule_message(self, delay, callback):
                callback()

            def update_display(self):
                pass

            def disconnect(self):
                pass

    else:
        raise RuntimeError(
            "Sunny requires a Live-compatible _Framework.ControlSurface host"
        ) from framework_error


from .configuration import DEFAULT_BIND_HOST as DEFAULT_BIND_HOST
from .configuration import DEFAULT_PORT as DEFAULT_PORT
from .configuration import load_native_configuration
from .diagnostics import RemoteLog
from .handler import LomHandler
from .managed import ManagedRegistry
from .native_control import current_peer, peer_scope
from .native_qualification import register_primary, unregister_primary
from .server import TcpServer, request_identity

if TYPE_CHECKING:
    pass

logger = logging.getLogger("sunny.remote_script")

# Scheduling deadline: a request Live's main thread has not begun by then is
# cancelled. Mirrored by SUNNY_REMOTE_SCRIPT_SCHEDULING_DEADLINE in the native
# transport, whose response deadline must exceed it (test_bridge_lifecycle.py).
LOM_REQUEST_TIMEOUT_SECONDS = 10.0
# After this long in one tick no further request starts on Live's main thread.
TICK_SECONDS = 0.05
# The same limit while a workflow is open. Its steps follow each other at once, and each
# verifies the whole Set, which takes longer than TICK_SECONDS in a large one.
WORKFLOW_TICK_SECONDS = 0.1


def _server_configuration() -> tuple[str, int]:
    """Read and validate the Remote Script's bridge configuration."""
    host, port, _ = load_native_configuration()
    return host, port


class SunnyControlSurface(ControlSurface):
    """Ableton Control Surface that hosts a TCP command server."""

    def __init__(self, c_instance):
        # Validate every configured role before Live, logging, durable state or sockets.
        host, port = _server_configuration()
        super().__init__(c_instance)
        self._initialise_request_lifecycle()
        # Every "sunny.*" record from this script is retained for clients that
        # cannot see Live's Log.txt (sunny_get_remote_log).
        self._remote_log = RemoteLog()
        sunny_logger = logging.getLogger("sunny")
        sunny_logger.setLevel(logging.INFO)
        sunny_logger.addHandler(self._remote_log)
        self._managed_registry = ManagedRegistry(self)
        self._handler = LomHandler(
            self,
            self._remote_log,
            envelope_authorizer=self._managed_registry.authorize_envelope,
            managed_registry=self._managed_registry,
        )
        self._managed_registry.attach_handler(self._handler)
        register_primary(self._managed_registry)
        self._server = TcpServer(
            host=host,
            port=port,
            handler=self._process_request,
        )
        self._server_thread: threading.Thread | None = None
        self._start_server()
        contract = "versioned_json" if "SUNNY_CONFIG_PATH" in os.environ else "legacy_environment"
        self.log_message(f"Sunny configuration contract: {contract}")
        self.log_message(f"Sunny Remote Script loaded for {host}:{port}")

    def _initialise_request_lifecycle(self) -> None:
        self._request_lock = threading.Lock()
        self._disconnected = False
        # Cancellation and execution of each request that Live has not started.
        self._pending_requests: dict[Callable[[str], None], Callable[[], None]] = {}
        # Ends the started request that needs further turns of Live's main thread.
        # No other request starts before it has ended.
        self._end_continuation: Callable[[str], None] | None = None

    def _start_server(self) -> None:
        """Start the TCP server in a background thread."""
        self._server_thread = threading.Thread(
            target=self._server.serve_forever,
            daemon=True,
            name="SunnyTcpServer",
        )
        self._server_thread.start()

    def _process_request(self, request: dict) -> dict:
        """Handle a single LOM request. Called from the server thread.

        All LOM access runs on the main thread. The server thread queues
        the request and waits for its result. A request that has not begun
        by the scheduling deadline is cancelled before it can touch Live.
        A connected accepted request waits for its definite outcome. If its
        peer leaves after entry, release only the socket waiter with explicit
        indeterminate delivery; the original Live callback and journal remain.
        """
        if LomHandler.is_remote_log_request(request):
            # Reads only the script's own log: no Live object, no main thread.
            return self._handler.handle(request)
        response = self._run_on_main_thread(request)
        self._log_outcome(request, response)
        return response

    @staticmethod
    def _log_outcome(request: dict, response: dict) -> None:
        """Record one line per request so remote clients can follow activity."""
        operation = request_identity(request)
        value = response.get("value")
        ordinary_outcome = (
            value.get("outcome")
            if isinstance(request, dict)
            and type(request.get("name")) is str
            and request["name"].startswith(("sunny_ordinary_", "sunny_legacy_", "sunny_managed_"))
            and isinstance(value, dict)
            else None
        )
        if response.get("success") and ordinary_outcome in {
            "declined",
            "partial",
            "indeterminate",
            "unknown_epoch",
            "unknown_operation",
            "unknown_scope",
        }:
            logger.warning("%s: %s: %s", operation, ordinary_outcome, value.get("error"))
        elif response.get("success"):
            logger.info("%s: %s", operation, ordinary_outcome or "ok")
        else:
            logger.warning("%s: %s", operation, response.get("error"))

    def _run_on_main_thread(self, request: dict) -> dict:
        """Queue one request for Live's main thread and wait for its outcome."""
        completed = threading.Event()
        outcome: dict[str, dict] = {}
        state = {"phase": "queued"}
        peer = current_peer()

        def cancel(reason: str) -> None:
            # All phase transitions and pending-set access hold _request_lock.
            state["phase"] = "cancelled"
            outcome["response"] = {"success": False, "error": reason}
            self._pending_requests.pop(cancel, None)
            completed.set()

        def conclude(response: dict) -> None:
            outcome["response"] = response
            with self._request_lock:
                state["phase"] = "completed"
            completed.set()

        def advance(steps: Generator[None, None, dict]) -> None:
            """Run one step now and the next in a later turn of Live's main thread."""
            if state["phase"] != "started":
                return
            try:
                with peer_scope(peer):
                    next(steps)
                self._end_continuation = lambda reason: end(steps, reason)
                self.schedule_message(1, lambda: advance(steps))
                return
            except StopIteration as done:
                response = done.value
            except Exception as exc:
                logger.error("Scheduled LOM request failed: %s", exc, exc_info=True)
                steps.close()
                response = {"success": False, "error": str(exc)}
            self._end_continuation = None
            conclude(response)
            self._offer_pending_requests()

        def end(steps: Generator[None, None, dict], reason: str) -> None:
            self._end_continuation = None
            steps.close()
            conclude({"success": False, "error": reason})

        def handle_on_main_thread() -> None:
            with self._request_lock:
                # Both Live's scheduler and this tick may offer the same request.
                if state["phase"] != "queued" or self._end_continuation is not None:
                    return
                if peer is not None and not peer.check():
                    cancel("Native peer disconnected; queued request cancelled")
                    return
                state["phase"] = "started"
                self._pending_requests.pop(cancel, None)
            try:
                with peer_scope(peer):
                    response = self._handler.handle(request)
            except Exception as exc:
                logger.error("Scheduled LOM request failed: %s", exc, exc_info=True)
                response = {"success": False, "error": str(exc)}
            if isinstance(response, dict):
                conclude(response)
            else:
                advance(response)

        with self._request_lock:
            if self._disconnected:
                return {"success": False, "error": "Sunny Remote Script disconnected"}
            self._pending_requests[cancel] = handle_on_main_thread

        try:
            self.schedule_message(0, handle_on_main_thread)
        except Exception as exc:
            logger.error("Could not schedule LOM request: %s", exc, exc_info=True)
            with self._request_lock:
                if state["phase"] == "queued":
                    cancel(f"Could not schedule LOM request: {exc}")

        deadline = time.monotonic() + LOM_REQUEST_TIMEOUT_SECONDS
        while not completed.wait(0.05):
            with self._request_lock:
                if peer is not None and not peer.check():
                    if state["phase"] == "queued":
                        cancel("Native peer disconnected; queued request cancelled")
                    elif state["phase"] == "started":
                        # The Live callback and original journal remain alive.
                        # Release only the disconnected socket's waiting worker.
                        return {
                            "success": False,
                            "error": "delivery indeterminate: native peer disconnected after "
                            "the callback began; the Live call may still execute",
                        }
                elif state["phase"] == "queued" and time.monotonic() >= deadline:
                    cancel(
                        "Timed out before Ableton's main thread began the request; "
                        "request cancelled"
                    )
        return outcome["response"]

    def _offer_pending_requests(self) -> None:
        """Schedule the requests that waited for a request of several turns."""
        with self._request_lock:
            waiting = tuple(self._pending_requests.items())
        for cancel, run in waiting:
            try:
                self.schedule_message(0, run)
            except Exception as exc:
                logger.error("Could not schedule LOM request: %s", exc, exc_info=True)
                with self._request_lock:
                    if cancel in self._pending_requests:
                        cancel(f"Could not schedule LOM request: {exc}")

    def update_display(self) -> None:
        """Called by Live on every tick; run scheduled work, then the socket worker.

        A request that arrives now runs now. Waiting for Live's scheduler would cost
        a client that sends one request after another two or three ticks for each.
        """
        super().update_display()
        server = getattr(self, "_server", None)
        if server is None:
            return
        registry = getattr(self, "_managed_registry", None)
        started = time.monotonic()
        served = False
        while self._end_continuation is None:
            workflow = served and registry is not None and registry.workflow_open
            server.share_interpreter(lambda: bool(self._pending_requests), served, workflow)
            with self._request_lock:
                run = next(iter(self._pending_requests.values()), None)
            limit = WORKFLOW_TICK_SECONDS if workflow else TICK_SECONDS
            if run is None or time.monotonic() - started >= limit:
                return
            run()
            served = True

    def disconnect(self) -> None:
        """Called by Ableton when the script is unloaded."""
        self.log_message("Sunny Remote Script disconnecting")
        with self._request_lock:
            self._disconnected = True
            for cancel in tuple(self._pending_requests):
                cancel("Sunny Remote Script disconnected; queued request cancelled")
        if self._end_continuation is not None:
            self._end_continuation("Sunny Remote Script disconnected before the request ended")
        if self._server:
            self._server.shutdown()
        registry = getattr(self, "_managed_registry", None)
        if registry is not None:
            unregister_primary(registry)
            registry._ordinary.close()
            registry._legacy.close()
        remote_log = getattr(self, "_remote_log", None)
        if remote_log is not None:
            logging.getLogger("sunny").removeHandler(remote_log)
        super().disconnect()
