"""The installed native server, launched exactly as the configured MCP client entry runs it.

The package is installed into a temporary per-user root and configured for the
real TCP bridge of the modelled Live (only the Live provider is modelled). The
MCP client's own command line drives authoring, saving, reopening, recovery
after the launcher is killed, managed realization and the native doctor.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import threading
import time
from contextlib import contextmanager
from pathlib import Path

import pytest
from native_package import Operators, make_package
from test_mcp_realization_workflow import (
    EvidenceClient,
    NativeWorkflow,
    _author,
    _literal_notes,
    _ok,
    _realize,
)

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="Native Windows installation")


@pytest.fixture
def installed(tmp_path, monkeypatch):
    """Install and configure one package for the modelled Live's actual bridge port."""
    workflow = NativeWorkflow(tmp_path / "live", monkeypatch)
    try:
        operators = Operators(tmp_path / "user")
        package = make_package(tmp_path / "packages", "e2e")
        operators.install(package)
        operators.configure(
            "-LiveHost", "127.0.0.1", "-LivePort", str(workflow.surface._server.bound_port)
        )
        # The configured file, not the legacy environment, selects the workspace.
        monkeypatch.delenv("SUNNY_WORKSPACE_PATH", raising=False)
        workflow.workspace = operators.workspace / "workspace.sunny.json"
        workflow.server_workspace = str(workflow.workspace)
        yield workflow, operators
        operators.run("Uninstall", "-RemoveWorkspace")
        assert not operators.root.exists()
    finally:
        workflow.close()


@contextmanager
def server(operators: Operators):
    """Run the MCP entry over real pipes and pin native authority with the doctor tool."""
    client = EvidenceClient(None, 0, host=None, command=operators.entry())
    try:
        deadline = time.monotonic() + 10.0
        while not (readiness := client.call("doctor_ableton")).get("read_only_ready"):
            assert time.monotonic() < deadline, readiness
            threading.Event().wait(0.1)
        yield client
    finally:
        client.close()


def _servers(root: Path) -> list[str]:
    """List running sunny-mcp.exe processes started from this install root."""
    query = (
        "Get-Process sunny-mcp -ErrorAction SilentlyContinue | Where-Object { $_.Path -like '"
        + str(root).replace("'", "''")
        + "\\*' } | ForEach-Object { $_.Id }"
    )
    completed = subprocess.run(
        ["pwsh", "-NoProfile", "-NonInteractive", "-Command", query],
        capture_output=True,
        text=True,
        timeout=30,
    )
    return completed.stdout.split()


def _loaded_modules(process: str) -> list[Path]:
    """Ask Windows which files the running process has mapped as modules."""
    completed = subprocess.run(
        ["pwsh", "-NoProfile", "-NonInteractive", "-Command"]
        + [f"(Get-Process -Id {process}).Modules | ForEach-Object {{ $_.FileName }}"],
        capture_output=True,
        text=True,
        timeout=30,
        check=True,
    )
    return [Path(line) for line in completed.stdout.split("\n") if line]


def _doctor(operators: Operators, *arguments: str) -> subprocess.CompletedProcess:
    """Run the installed version's own native doctor."""
    version = operators.root / "versions" / operators.state()["current"]["id"]
    return subprocess.run(
        operators.command(
            version / "installer" / "windows" / "SunnyDoctor.ps1",
            "-Native",
            "-InstallRoot",
            str(operators.root),
            "-TimeoutSeconds",
            "30",
            *arguments,
        ),
        capture_output=True,
        text=True,
        timeout=90,
        env=operators.environment,
    )


def test_installed_server_authors_reopens_recovers_and_realizes(installed):
    """Author, save, reopen, survive a killed launcher and realize against modelled Live."""
    workflow, operators = installed
    with server(operators) as client:
        _author(client, workflow)
        created = _realize(client, "project_realization_create")
        assert created["success"] and created["history_saved"], created
        clip = workflow.live.song.tracks[1].clip_slots[0].clip
        assert _literal_notes(clip) == [(1, 60, 0.0, 1.0, 80.0), (2, 67, 2.0, 0.5, 72.0)]
        _ok(client, "workspace_save", path=workflow.server_workspace)
        # The Visual C++ runtime comes from the package, not from a redistributable
        # that another machine may lack; everything else belongs to Windows.
        (process,) = _servers(operators.root)
        own = operators.root / "versions" / operators.state()["current"]["id"] / "bin"
        modules = _loaded_modules(process)
        assert {path.name.lower() for path in modules if path.parent == own} == {
            path.name.lower() for path in own.iterdir()
        }
        windows = Path(os.environ["SystemRoot"])
        assert not [
            path for path in modules if path.parent != own and not path.is_relative_to(windows)
        ]
    with server(operators) as reopened:
        saved_revision = _ok(reopened, "get_project_json", score_id=1)["project"]["revision"]
        durable = _ok(reopened, "project_realization_inspect", attempt_id=created["attempt_id"])
        assert durable["receipt"] == created["receipt"]
        _ok(
            reopened,
            "score_transpose",
            score_id=1,
            region={"start_bar": 1, "end_bar": 1},
            interval={"chromatic": 2, "diatonic": 1},
        )
        updated = _realize(reopened, "project_realization_update")
        assert updated["success"] and updated["history_saved"], updated
        assert _literal_notes(clip)[0][1] == 62
        # Kill the launcher without closing stdin; its job must take the server down.
        reopened._process.kill()
        reopened._process.wait(timeout=10)
        deadline = time.monotonic() + 10
        while _servers(operators.root):
            assert time.monotonic() < deadline, "the installed server outlived its launcher"
            time.sleep(0.1)
    with server(operators) as recovered:
        receipt = _ok(recovered, "project_realization_inspect", attempt_id=updated["attempt_id"])
        assert receipt["receipt"] == updated["receipt"] and receipt["dispatch_fenced"]
        # Reopen restores the last save; the durable history kept the later
        # update, and nothing was replayed into Live by the restart.
        assert (
            _ok(recovered, "get_project_json", score_id=1)["project"]["revision"] == saved_revision
        )
        assert _literal_notes(clip)[0][1] == 62
        assert workflow.managed_calls.count("sunny_managed_create_clip") == 1
        assert workflow.managed_calls.count("sunny_managed_update_notes") == 1
    assert len(workflow.live.song.tracks) == 2
    doctor = _doctor(operators)
    report = json.loads(doctor.stdout)
    assert doctor.returncode == 0 and report["read_only_ready"], doctor.stdout + doctor.stderr
    assert report["launcher"] == "windows_native_server" and report["cleanup"]["owned_job_absent"]
    assert (
        report["doctor"]["observed_bridge"]["source_sha256"]
        == (operators.state()["current"]["bridge_source_sha256"])
    )


def test_native_confirm_accepts_the_doctor_report_and_releases_the_next_update(
    tmp_path, monkeypatch
):
    """A paired library keeps its earlier bridge until the active one is confirmed."""
    workflow = NativeWorkflow(tmp_path / "live", monkeypatch)
    try:
        monkeypatch.delenv("SUNNY_WORKSPACE_PATH", raising=False)
        operators = Operators(tmp_path / "user")
        library = tmp_path / "User Library"
        library.mkdir()
        first, second, third = (make_package(tmp_path / "packages", label) for label in "abc")
        operators.install(first, "-UserLibraryPath", str(library))
        operators.configure(
            "-LiveHost", "127.0.0.1", "-LivePort", str(workflow.surface._server.bound_port)
        )
        library_state = library / "Remote Scripts" / ".sunny-managed" / "state.json"

        def library_health():
            return json.loads(library_state.read_text(encoding="utf-8-sig"))["native_health"]

        early, fresh = tmp_path / "early.json", tmp_path / "fresh.json"
        assert _doctor(operators, "-ExportPath", str(early)).returncode == 0
        operators.install(second, action="Update")

        def refused(action, *arguments):
            before = operators.state()
            if action == "Update":
                code, _, error = operators.install(third, action=action, check=False)
            else:
                code, _, error = operators.run(action, *arguments, check=False)
            assert code == 1 and operators.state() == before
            assert library_health() != "paired_read_only_ready"
            return error

        assert "Confirm the active release" in refused("Update")
        assert "doctor export" in refused("Confirm")
        assert "predates activation" in refused("Confirm", "-DoctorReport", str(early))
        assert _doctor(operators, "-ExportPath", str(fresh)).returncode == 0
        _, confirmed, _ = operators.run("Confirm", "-DoctorReport", str(fresh))
        assert confirmed["native_health"] == library_health() == "paired_read_only_ready"
        assert confirmed["active"]["manifest_sha256"] == second[1]
        _, updated, _ = operators.install(third, action="Update")
        assert updated["current"]["package_sha256"] == third[1]
        assert updated["previous"]["package_sha256"] == second[1]
        assert library_health() != "paired_read_only_ready"
        operators.run("Uninstall", "-RemoveWorkspace")
        code, _, error = operators.run("Confirm", "-DoctorReport", str(fresh), check=False)
        assert code == 1 and "not installed" in error
    finally:
        workflow.close()
