"""Exercise bounded production stdio with real pipes and an unread or closed client."""

from __future__ import annotations

import json
import os
import subprocess
import threading
import time
from contextlib import contextmanager

import pytest
from test_live_end_to_end import _sunny_mcp_binary


def send(process: subprocess.Popen, request: dict) -> None:
    """Keep client input open while independently controlling output ownership."""
    process.stdin.write(json.dumps(request).encode() + b"\n")
    process.stdin.flush()


@contextmanager
def running():
    """Launch one actual offline executable and always reap its exact child."""
    environment = {key: value for key, value in os.environ.items() if not key.startswith("SUNNY_")}
    process = subprocess.Popen(
        [str(_sunny_mcp_binary())],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=environment,
    )
    try:
        send(
            process,
            {
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {"protocolVersion": "2025-11-25"},
            },
        )
        # Windows select() accepts sockets only. Read exactly one line and stop before
        # testing backpressure, so nothing can drain the inventory response.
        result: list[bytes] = []
        reader = threading.Thread(target=lambda: result.append(process.stdout.readline()))
        reader.start()
        reader.join(timeout=3)
        assert not reader.is_alive(), "No initialize reply"
        assert result and result[0], "Sunny exited before initialize"
        assert json.loads(result[0])["id"] == 1
        yield process
    finally:
        if process.poll() is None:
            process.kill()
        process.wait(timeout=3)
        for pipe in (process.stdin, process.stdout, process.stderr):
            if not pipe.closed:
                pipe.close()


def test_unread_stdout_expires_and_reaps_while_stdin_remains_open():
    """An inventory larger than the actual OS pipe must trigger the finite output deadline."""
    with running() as process:
        send(process, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        started = time.monotonic()
        assert process.wait(timeout=8) == 1
        assert time.monotonic() - started < 7
        assert not process.stdin.closed
        assert b"bounded I/O" in process.stderr.read()


def test_closed_stdout_is_contained_and_revokes_the_open_input_session():
    """EPIPE must become a normal diagnosed failure, with no signal-killed process."""
    with running() as process:
        process.stdout.close()
        send(process, {"jsonrpc": "2.0", "id": 2, "method": "ping"})
        assert process.wait(timeout=3) == 1
        assert not process.stdin.closed
        assert b"bounded I/O" in process.stderr.read()


def test_idle_input_eof_releases_the_owned_session_promptly():
    """The normal client disconnect keeps successful initialization and exits cleanly."""
    with running() as process:
        process.stdin.close()
        assert process.wait(timeout=3) == 0
        assert process.stdout.read() == b""
        diagnostics = process.stderr.read()
        assert b"running offline" in diagnostics
        assert b"fatal" not in diagnostics


def test_every_advertised_input_schema_is_valid_json_schema():
    """MCP clients compile each schema with an ordinary JSON Schema 2020-12 validator."""
    validator = pytest.importorskip("jsonschema").Draft202012Validator
    with running() as process:
        send(process, {"jsonrpc": "2.0", "id": 2, "method": "tools/list"})
        tools = json.loads(process.stdout.readline())["result"]["tools"]
    assert len(tools) > 100 and len({tool["name"] for tool in tools}) == len(tools)
    for tool in tools:
        schema = tool["inputSchema"]
        validator.check_schema(schema)
        assert schema["type"] == "object", tool["name"]
        assert set(schema.get("required", ())) <= set(schema.get("properties", {})), tool["name"]
