"""The Live qualification kit shipped in the native package, run against its installed server.

The package is installed and configured by its own operators in a temporary per-user
tree, and the kit is the installed copy. Its commands start the real launcher and
server and reach the real Remote Script and diagnostic probe over TCP. Only Live is
modelled, so nothing here is evidence for a real-Live obligation.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import socket
import subprocess
import sys
import zipfile
from pathlib import Path
from types import ModuleType, SimpleNamespace

import pytest
from live_model import Track
from native_package import AMBIGUOUS, ROOT, Operators, make_package, repackage
from test_mcp_realization_workflow import NativeWorkflow, _author, _literal_notes, _realize

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="Native Windows installation")

SCRATCH = "SUNNY_HOST_QUALIFICATION_MODELLED"
CUE = (8.0, "SUNNY_HOST_PROBE_CUE")


class Installation:
    """One installed package, its separately known checksum and its shipped kit."""

    def __init__(self, base: Path):
        """Install a package that states a committed source, as a release build does."""
        output = base / "packages"
        built, _ = make_package(output, "kit")
        archive, digest = repackage(built, output, "qual", {}, committed=True)
        with zipfile.ZipFile(archive) as package:
            manifest = package.read(archive.stem + "/package.json")
        self.checksum = hashlib.sha256(manifest).hexdigest()
        self.manifest = json.loads(manifest)
        self.operators = Operators(base / "user")
        self.operators.install((archive, digest))
        self.root = self.operators.root
        self.release = self.root / "versions" / archive.stem
        self.kit = self.release / "operator" / "live_qualification"

    def configure(self, workspace: Path, port: int, **selected) -> dict:
        """Point the installed server at one port and describe that launch to the kit."""
        self.operators.workspace = workspace
        self.operators.configure("-LiveHost", "127.0.0.1", "-LivePort", str(port))
        contract = self.manifest["bridge"]["contract"]
        saved = str(workspace / "workspace.sunny.json")
        configuration = json.loads((self.kit / "configuration.json").read_text())
        configuration.update(
            launch_kind="native",
            release_directory=str(self.release),
            expected_release_manifest_sha256=self.checksum,
            expected_commit=self.manifest["source"]["revision"],
            expected_bridge_source_sha256=self.manifest["bridge"]["source_sha256"],
            expected_bridge_protocol_version=contract["bridge_protocol_version"],
            expected_target_snapshot_schema_version=contract["target_snapshot_schema_version"],
            bridge_host="127.0.0.1",
            bridge_port=port,
            diagnostic_host="127.0.0.1",
            scratch_set_name=SCRATCH,
            host_live_version="12.4.0",
            host_edition="Modelled Suite",
            host_os="Modelled Windows",
            mcp_command=self.operators.entry(),
            host_workspace=saved,
            server_workspace=saved,
            host_mount_directory=str(workspace),
            server_mount_prefix=str(workspace),
        )
        configuration.update(selected)
        return configuration

    def command(self, script: str, *arguments: str) -> list[str]:
        """Return one kit command exactly as a maintainer runs it."""
        return [sys.executable, str(self.kit / script), *arguments]

    def run(self, script: str, *arguments: str) -> subprocess.CompletedProcess:
        """Run one kit command to completion."""
        return subprocess.run(
            self.command(script, *arguments),
            capture_output=True,
            text=True,
            timeout=120,
            env=self.operators.environment,
        )

    def verify(self) -> dict:
        """Verify the installed version against the separately known manifest checksum."""
        completed = self.run(
            "verify_artifacts.py",
            "--package",
            str(self.release),
            "--expected-manifest-sha256",
            self.checksum,
        )
        assert completed.returncode == 0, completed.stderr
        return json.loads(completed.stdout)


@pytest.fixture(scope="module")
def installation(tmp_path_factory):
    """Install once; every test selects its own workspace and restores what it changes."""
    installed = Installation(tmp_path_factory.mktemp("native-kit"))
    yield installed
    installed.operators.run("Uninstall", "-RemoveWorkspace")
    assert not installed.root.exists()


@pytest.fixture
def host(tmp_path, monkeypatch, installation):
    """Model a stopped scratch Set behind the real bridge and the shipped diagnostic probe."""
    workflow = NativeWorkflow(tmp_path / "live", monkeypatch)
    for name in AMBIGUOUS:
        monkeypatch.delenv(name, raising=False)
    workflow.live.song.name = SCRATCH
    off = 2
    monkeypatch.setattr(Track, "monitoring_states", SimpleNamespace(OFF=off), raising=False)
    monkeypatch.setattr(Track, "current_monitoring_state", off, raising=False)

    class ControlSurface:
        """Supply only the framework calls that the probe makes."""

        def __init__(self, c_instance):
            self._c_instance = c_instance

        def song(self):
            return workflow.live.song

        def schedule_message(self, delay, callback):
            workflow.main_thread.schedule_message(delay, callback)

        def log_message(self, message):
            pass

        def disconnect(self):
            pass

    framework, controls = ModuleType("_Framework"), ModuleType("_Framework.ControlSurface")
    controls.ControlSurface = ControlSurface
    monkeypatch.setitem(sys.modules, "_Framework", framework)
    monkeypatch.setitem(sys.modules, "_Framework.ControlSurface", controls)
    workflow.probe_port = free_port()
    monkeypatch.setenv("SUNNY_PROBE_PORT", str(workflow.probe_port))
    source = installation.kit / "SunnyHostProbe" / "probe.py"
    module = ModuleType("installed_host_probe")
    exec(compile(source.read_bytes(), str(source), "exec"), module.__dict__)
    probe = None
    try:
        probe = workflow.main_thread.call(lambda: module.HostProbe(object()))
        yield workflow
    finally:
        if probe is not None:
            probe.disconnect()
        workflow.close()


def free_port() -> int:
    """Ask Windows for a currently unused loopback port."""
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return listener.getsockname()[1]


def write(path: Path, value: dict) -> Path:
    """Keep the qualification configuration outside the installed version."""
    path.write_text(json.dumps(value), encoding="utf-8")
    return path


def rows(path: Path) -> list[dict]:
    """Read one evidence log."""
    return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines()]


def load_common(installation: Installation) -> ModuleType:
    """Load the installed kit's transport helper from its exact bytes."""
    path = installation.kit / "common.py"
    module = ModuleType("common")
    module.__file__ = str(path)
    exec(compile(path.read_bytes(), str(path), "exec"), module.__dict__)
    return module


def test_shipped_kit_is_the_reviewed_kit_and_marks_nothing_observed(installation):
    """The package holds every kit byte, and local work leaves all obligations untested."""
    source = ROOT / "tools"
    expected = {
        "live_qualification/" + path.relative_to(source / "live_qualification").as_posix(): path
        for path in (source / "live_qualification").rglob("*")
        if path.is_file() and "__pycache__" not in path.parts
    }
    expected.update({name: source / name for name in ("doctor.py", "release.py")})
    operator = installation.release / "operator"
    for name, path in expected.items():
        assert (operator / name).read_bytes() == path.read_bytes(), name
    shipped = {
        path.relative_to(operator).as_posix()
        for path in installation.kit.rglob("*")
        if path.is_file()
    }
    assert shipped == {name for name in expected if name.startswith("live_qualification/")}
    obligations = json.loads((installation.kit / "obligations.json").read_text())
    groups = obligations["every_obligation"]
    assert len(groups) == 23 and {row["status"] for row in groups} == {"untested"}
    verified = installation.verify()
    assert verified["host_executed"] is False
    assert verified["qualification"] == {"native_live": "pending"}
    assert verified["source_revision"] == installation.manifest["source"]["revision"]
    assert verified["server_sha256"] == installation.manifest["server"]["sha256"]


def test_inventory_doctor_and_one_scratch_gated_write_use_the_installed_server(
    installation, host, tmp_path
):
    """Approval is recorded from read-only evidence; only the exact approved Set is written."""
    evidence = tmp_path / "evidence"
    configuration = installation.configure(
        tmp_path / "workspace",
        host.surface._server.bound_port,
        diagnostic_port=host.probe_port,
        evidence_directory=str(evidence),
    )
    selected = write(tmp_path / "qualification.json", configuration)
    observed = installation.run("host_runner.py", "--config", str(selected), "inventory")
    assert observed.returncode == 0, observed.stderr
    (inventory,) = evidence.glob("*-inventory.json")
    capture = json.loads(inventory.read_text())
    assert capture["set_name"]["value"] == SCRATCH and capture["version"] == "12.4.0"
    original = capture["primary_context"]

    def cue(*approval):
        return installation.run(
            "host_runner.py",
            "--config",
            str(selected),
            "--arguments",
            str(installation.kit / "requests" / "cue.json"),
            *approval,
            "bridge",
        )

    song = host.live.song
    refused = cue()
    assert refused.returncode == 1 and "--scratch-approved" in refused.stderr
    refused = cue("--scratch-approved")
    assert refused.returncode == 1 and "approved original scratch" in refused.stderr
    approved = {
        "scratch_bridge_instance": original["bridge_instance"],
        "scratch_document_token": original["document_token"],
    }
    write(selected, {**configuration, **approved, "scratch_document_token": "0" * 32})
    refused = cue("--scratch-approved")
    assert refused.returncode == 1 and "differs from original approval" in refused.stderr
    assert not song.cue_points and not (tmp_path / "workspace" / "workspace.sunny.json").exists()

    for log in evidence.glob("*-bridge.jsonl"):
        log.unlink()  # Names have one-second resolution; keep only the approved run below.
    write(selected, {**configuration, **approved})
    applied = cue("--scratch-approved")
    assert applied.returncode == 0, applied.stderr
    assert [(point.time, point.name) for point in song.cue_points] == [CUE]
    assert song.current_song_time == 0.0
    (log,) = evidence.glob("*-bridge.jsonl")
    entries = rows(log)
    metadata = entries[0]
    assert metadata["actual_host_qualification"] == "pending"
    assert metadata["configuration"]["launch_kind"] == "native"
    tools = [
        row["request"]["params"]["name"]
        for row in entries
        if row["kind"] == "mcp_request" and row["request"]["method"] == "tools/call"
    ]
    assert tools == ["doctor_ableton", "workspace_save", "legacy_ableton_request"]
    receipt = next(row for row in entries if row["kind"] == "legacy_gateway_complete_receipt")
    assert receipt["result"]["success"] is True
    cleanup = next(row["cleanup"] for row in entries if row["kind"] == "mcp_owned_cleanup")
    assert cleanup["success"] is True and cleanup["process_scope"] == "owned_windows_job"
    installation.verify()


def test_lost_reply_is_fenced_once_and_reconciled_with_the_original_token(
    installation, host, tmp_path, monkeypatch
):
    """The proxy reads the running server's private ledger; nothing is dispatched twice."""
    proxy_port = free_port()
    configuration = installation.configure(
        tmp_path / "workspace",
        proxy_port,
        bridge_port=host.surface._server.bound_port,
        diagnostic_port=host.probe_port,
        evidence_directory=str(tmp_path / "evidence"),
        scratch_bridge_instance=host.surface._managed_registry._bridge_instance,
        scratch_document_token=host.surface._managed_registry._document_token,
    )
    selected = write(tmp_path / "qualification.json", configuration)
    host.workspace = Path(configuration["host_workspace"])
    host.server_workspace = configuration["server_workspace"]
    log, session = tmp_path / "proxy.jsonl", tmp_path / "session.jsonl"
    proxy = subprocess.Popen(
        installation.command(
            "fault_proxy.py",
            "--config",
            str(selected),
            "--listen-port",
            str(proxy_port),
            "--drop-method",
            "sunny_managed_create_clip",
            "--log",
            str(log),
        ),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        env=installation.operators.environment,
    )
    try:
        assert "Fault proxy ready" in (ready := proxy.stdout.readline()), ready
        common = load_common(installation)
        with common.Mcp(configuration, session) as client:
            common.prime_native_session(client, configuration)
            _author(client, host)
            uncertain = _realize(client, "project_realization_create")
        assert uncertain["success"] is False and uncertain["history_saved"], uncertain
        assert uncertain["receipt"]["delivery"] == "sent_without_valid_response"
        token = uncertain["attempt_id"]
        clip = host.live.song.tracks[1].clip_slots[0].clip
        notes = [(1, 60, 0.0, 1.0, 80.0), (2, 67, 2.0, 0.5, 72.0)]
        assert _literal_notes(clip) == notes
        reconciled = installation.run(
            "host_runner.py", "--config", str(selected), "--attempt", token, "reconcile"
        )
        assert reconciled.returncode == 0, reconciled.stderr
    finally:
        proxy.kill()
        proxy.communicate(timeout=10)
    (evidence,) = (tmp_path / "evidence").glob("*-reconcile.jsonl")
    results = [
        row["response_result"]["structuredContent"]
        if "structuredContent" in row["response_result"]
        else json.loads(row["response_result"]["content"][0]["text"])
        for row in rows(evidence)
        if row["kind"] == "mcp_response" and "content" in row["response_result"]
    ]
    (settled,) = [result for result in results if result.get("attempt_id") == token]
    assert settled["receipt"]["outcome"] == "acknowledged"
    assert settled["mutation_retried"] is False and settled["history_saved"] is True
    entries = rows(log)
    fences = [row for row in entries if row["kind"] == "actual_predispatch_fence"]
    assert [row["token"] for row in fences] == [token]
    assert fences[0]["entry"]["dispatch_state"] == "may_have_sent"
    assert fences[0]["ledger"] == str(host.history_ledger())
    dropped = [row for row in entries if row["kind"] == "reply_deliberately_dropped"]
    assert [row["original_token"] for row in dropped] == [token]
    forwarded = [row["request"]["name"] for row in entries if row["kind"] == "forward_once"]
    assert forwarded.count("sunny_managed_create_clip") == 1
    assert host.managed_calls.count("sunny_managed_create_clip") == 1
    assert _literal_notes(clip) == notes and len(host.live.song.tracks) == 2
    installation.verify()


def flip(path: Path) -> None:
    """Change one byte and keep the size."""
    data = path.read_bytes()
    path.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))


@pytest.fixture
def launch(installation, tmp_path, monkeypatch):
    """Offer one admitted launch, then prove that no refusal reaches a process or socket."""
    for name in AMBIGUOUS:
        monkeypatch.delenv(name, raising=False)
    configuration = installation.configure(tmp_path / "workspace", 9001)
    common = load_common(installation)
    common.verify_selected_release(configuration)
    assert common.qualification_command(configuration, None) == installation.operators.entry()

    def refuse(match):
        with monkeypatch.context() as blocked:
            for owner, name in ((subprocess, "Popen"), (socket, "socket")):
                blocked.setattr(owner, name, lambda *a, **k: pytest.fail("Refused launch ran"))
            with pytest.raises(ValueError, match=match):
                common.Mcp(configuration, tmp_path / "no-effect.jsonl")
        assert not (tmp_path / "no-effect.jsonl").exists()

    return installation, configuration, refuse


@pytest.mark.parametrize(
    "path",
    [
        "bin/sunny-mcp.exe",
        "installer/windows/SunnyClient.ps1",
        "remote_script/Sunny/server.py",
        "operator/live_qualification/host_runner.py",
        "operator/live_qualification/common.py",
        "operator/release.py",
        "package.json",
    ],
)
def test_changed_package_bytes_are_refused_before_launch(launch, path):
    """One changed byte in the server, launcher, bridge, kit or manifest stops the run."""
    installation, _, refuse = launch
    target = installation.release / path
    original = target.read_bytes()
    try:
        flip(target)
        refuse("inventory mismatch|differs from the|bytes differ")
    finally:
        target.write_bytes(original)


@pytest.mark.parametrize("name", ["bin/version.dll", "release.json", "operator/__pycache__/x.pyc"])
def test_unlisted_file_is_refused_before_launch(launch, name):
    """A planted DLL or any other unlisted file is not part of the verified package."""
    installation, _, refuse = launch
    target = installation.release / name
    target.parent.mkdir(exist_ok=True)
    try:
        target.write_bytes(b"planted")
        refuse("inventory mismatch")
    finally:
        target.unlink()
        if target.parent.name == "__pycache__":
            target.parent.rmdir()


@pytest.mark.parametrize(
    "field,value,match",
    [
        ("expected_release_manifest_sha256", "0" * 64, "separately retained"),
        ("expected_release_manifest_sha256", None, "separately retained"),
        ("expected_bridge_source_sha256", "0" * 64, "configuration differs"),
        ("expected_bridge_protocol_version", 1, "configuration differs"),
        ("expected_target_snapshot_schema_version", 1, "configuration differs"),
        ("expected_commit", "0" * 40, "configuration differs"),
        ("image_local_immutable_id", "sha256:" + "a" * 64, "configuration differs"),
        ("launch_kind", "wsl", "launch_kind"),
        ("launch_kind", True, "launch_kind"),
        ("launch_kind", "docker", "release manifest"),
        ("server_workspace", "C:\\other\\workspace.sunny.json", "Workspace"),
        ("host_workspace", "C:\\other\\workspace.sunny.json", "Workspace"),
        ("server_mount_prefix", "/data", "Workspace"),
    ],
)
def test_wrong_checksum_pairing_or_identity_is_refused_before_launch(launch, field, value, match):
    """The external configuration must describe this package and this workspace exactly."""
    _, configuration, refuse = launch
    configuration[field] = value
    refuse(match)


@pytest.mark.parametrize(
    "fault",
    ["extra", "override", "direct_server", "shell", "root", "profile", "docker", "text", "empty"],
)
def test_only_the_exact_installed_launcher_entry_is_admitted(launch, fault):
    """No extra argument, other program, other root or alternate configuration is launched."""
    installation, configuration, refuse = launch
    command = configuration["mcp_command"]
    if fault == "extra":
        command.append("-Verbose")
    elif fault == "override":
        command += ["-ConfigurationFile", str(installation.root / "configuration.json")]
    elif fault == "direct_server":
        configuration["mcp_command"] = [str(installation.release / "bin" / "sunny-mcp.exe")]
    elif fault == "shell":
        command[0] = str(Path(os.environ["SystemRoot"]) / "System32" / "cmd.exe")
    elif fault == "root":
        command[-1] = str(installation.root.parent)
    elif fault == "profile":
        command.remove("-NoProfile")
    elif fault == "docker":
        configuration["mcp_command"] = ["docker", "run", "-i", "--rm", "sha256:" + "a" * 64]
    else:
        configuration["mcp_command"] = " ".join(command) if fault == "text" else []
    refuse("exact installed launcher entry")


@pytest.mark.parametrize(
    "fault", ["launcher", "configuration", "version", "server", "pending", "unconfigured"]
)
def test_installation_that_would_run_something_else_is_refused(launch, fault):
    """The launcher follows state.json, so that state must select the verified version."""
    installation, _, refuse = launch
    name = {"launcher": "SunnyClient.ps1", "configuration": "configuration.json"}.get(
        fault, "state.json"
    )
    target = installation.root / name
    original = target.read_bytes()
    try:
        if name != "state.json":
            target.write_bytes(original + b"\n")
        else:
            state = json.loads(original.decode("utf-8-sig"))
            if fault == "version":
                state["current"]["id"] = "sunny-0.0.1-000000000000-windows-x64"
            elif fault == "server":
                state["current"]["server_sha256"] = "0" * 64
            elif fault == "pending":
                state["pending"] = {"operation": "install", "phase": "prepared"}
            else:
                state["configured"] = None
            target.write_text(json.dumps(state), encoding="utf-8")
        refuse("not the current, unchanged and configured")
    finally:
        target.write_bytes(original)


@pytest.mark.parametrize("fault", ["recorded_extra", "unrecorded_shell"])
def test_launcher_entry_needs_both_the_literal_profile_and_the_record(launch, tmp_path, fault):
    """An altered record cannot widen the profile, nor a profile replace the recorded shell."""
    installation, configuration, refuse = launch
    target = installation.root / "state.json"
    original = target.read_bytes()
    try:
        if fault == "recorded_extra":
            state = json.loads(original.decode("utf-8-sig"))
            state["configured"]["entry"]["args"].append("-Verbose")
            target.write_text(json.dumps(state), encoding="utf-8")
            configuration["mcp_command"].append("-Verbose")
        else:
            configuration["mcp_command"][0] = str(tmp_path / "pwsh.exe")
        refuse("exact installed launcher entry")
    finally:
        target.write_bytes(original)


def test_offline_production_configuration_is_refused(launch, tmp_path):
    """A server without a Live route cannot produce any native observation."""
    installation, configuration, refuse = launch
    installation.operators.configure()
    refuse("transport differs")


@pytest.mark.parametrize("name", AMBIGUOUS)
def test_inherited_server_setting_is_refused_before_launch(launch, monkeypatch, name):
    """The installed production JSON is the only configuration a qualification may use."""
    _, _, refuse = launch
    monkeypatch.setenv(name, "9001")
    refuse("inherited setting")


@pytest.mark.parametrize(
    "fault",
    ["version", "root", "component", "launcher", "workspace", "workspace_file", "parent_step"],
)
def test_redirected_paths_are_refused_before_launch(launch, tmp_path, fault):
    """Identical bytes behind a junction or link are still not the installed unit."""
    import _winapi

    installation, configuration, refuse = launch
    moved = tmp_path / "moved"
    alias = tmp_path / "alias"
    restore = None
    if fault in ("version", "root"):
        target = installation.release if fault == "version" else installation.root
        _winapi.CreateJunction(str(target), str(alias))
        redirected = alias if fault == "version" else alias / "versions" / installation.release.name
        configuration["release_directory"] = str(redirected)
        if fault == "root":
            command = configuration["mcp_command"]
            command[command.index("-File") + 1] = str(alias / "SunnyClient.ps1")
            command[-1] = str(alias)
        match = "physical path"
    elif fault == "component":
        original = installation.release / "bin"
        shutil.copytree(original, moved)
        original.rename(alias)
        _winapi.CreateJunction(str(moved), str(original))
        restore = (original, alias)
        match = "redirected path"
    elif fault == "launcher":
        original = installation.root / "SunnyClient.ps1"
        original.rename(moved)
        original.symlink_to(moved)
        restore = (original, moved)
        match = "physical path"
    elif fault == "workspace":
        workspace = tmp_path / "workspace"
        workspace.rename(moved)
        _winapi.CreateJunction(str(moved), str(workspace))
        match = "physical path"
    elif fault == "workspace_file":
        moved.write_text("{}")
        Path(configuration["host_workspace"]).symlink_to(moved)
        match = "physical path"
    else:
        configuration["release_directory"] = str(installation.release / ".." / "missing")
        match = "physical path"
    try:
        refuse(match)
    finally:
        if restore is not None:
            link, original = restore
            link.unlink() if link.is_symlink() else os.rmdir(link)
            original.rename(link)
        if alias.exists():
            os.rmdir(alias)


def test_package_from_uncommitted_source_is_refused(installation, tmp_path):
    """Qualification evidence must name a revision that describes the qualified bytes."""
    source = json.loads(json.dumps(installation.manifest))
    source["source"]["modified"] = True
    root = tmp_path / installation.release.name
    shutil.copytree(installation.release, root)
    data = json.dumps(source).encode()
    (root / "package.json").write_bytes(data)
    completed = subprocess.run(
        [
            sys.executable,
            str(root / "operator" / "live_qualification" / "verify_artifacts.py"),
            "--package",
            str(root),
            "--expected-manifest-sha256",
            hashlib.sha256(data).hexdigest(),
        ],
        capture_output=True,
        text=True,
        timeout=60,
    )
    assert completed.returncode != 0 and "not a committed revision" in completed.stderr
