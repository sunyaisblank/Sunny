"""The native Windows package and its per-user lifecycle on a real NTFS volume.

Packages come from the actual build through the same script as the
sunny-windows-package target. Every install root, workspace, User Library and
MCP client file is temporary; the real per-user locations are never touched.
"""

from __future__ import annotations

import importlib.util
import json
import os
import stat
import subprocess
import sys
import time
import zipfile
from pathlib import Path

import pytest
from native_package import (
    ROOT,
    Operators,
    build_directory,
    make_package,
    pe_imports,
    repackage,
    sha256,
)

pytestmark = pytest.mark.skipif(sys.platform != "win32", reason="Native Windows package")

SPEC = importlib.util.spec_from_file_location("sunny_release", ROOT / "tools" / "release.py")
assert SPEC and SPEC.loader
release = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(release)
VC_RUNTIME = ("vcruntime", "msvcp", "concrt", "vccorlib", "vcomp", "ucrtbased")


@pytest.fixture(scope="module")
def packages(tmp_path_factory):
    """Two distinct packages of the current build, as an update would deliver them."""
    output = tmp_path_factory.mktemp("Sunny-packages")
    return {label: make_package(output, label) for label in ("a", "b")}


@pytest.fixture
def operators(tmp_path):
    """Operators bound to one disposable per-user tree."""
    return Operators(tmp_path)


def _extract(package, destination: Path) -> Path:
    archive, _ = package
    with zipfile.ZipFile(archive) as opened:
        opened.extractall(destination)
    (top,) = destination.iterdir()
    return top


def test_package_inventory_bridge_and_checksum_are_independently_consistent(packages, tmp_path):
    """Every byte is listed once and the bridge matches the release verifier's own reading."""
    archive, digest = packages["a"]
    assert archive.with_name(archive.name + ".sha256").read_text() == f"{digest}  {archive.name}\n"
    top = _extract(packages["a"], tmp_path)
    manifest = json.loads((top / "package.json").read_text())
    assert manifest["package"] == {"id": top.name, "platform": "windows-x64"}
    observed = release.file_inventory(top)
    listed = sorted(manifest["files"], key=lambda row: row["path"])
    assert (
        sorted((r for r in observed if r["path"] != "package.json"), key=lambda r: r["path"])
        == listed
    )
    bridge = release.bridge_info(top / "remote_script" / "Sunny")
    assert manifest["bridge"] == bridge
    built = build_directory() / "remote_script" / "Sunny" / "source.sha256"
    assert bridge["source_sha256"] == built.read_text().strip()
    assert manifest["server"]["sha256"] == sha256(top / "bin" / "sunny-mcp.exe")
    paths = {row["path"] for row in manifest["files"]}
    assert {f"installer/windows/{name}" for name in ("Sunny.ps1", "SunnyClient.ps1")} <= paths


def test_server_imports_only_bundled_runtime_or_windows_dlls(packages, tmp_path):
    """The server runs without build tools: Visual C++ runtime DLLs ship beside it."""
    top = _extract(packages["a"], tmp_path)
    binaries = top / "bin"
    system = Path(os.environ["SystemRoot"]) / "System32"
    pending, seen = ["sunny-mcp.exe"], set()
    while pending:
        for name in pe_imports(binaries / pending.pop()):
            if name in seen:
                continue
            seen.add(name)
            if (binaries / name).is_file():
                pending.append(name)
            else:
                assert not name.startswith(VC_RUNTIME), f"{name} must be bundled"
                assert name.startswith(("api-ms-win-", "ext-ms-win-")) or (system / name).is_file()
    bundled = {path.name.lower() for path in binaries.glob("*.dll")}
    assert "vcruntime140.dll" in bundled and bundled <= seen  # Only DLLs the server reaches.
    manifest = json.loads((top / "package.json").read_text())
    assert {row["name"] for row in manifest["runtime_imports"]} == seen
    environment = {"SystemRoot": os.environ["SystemRoot"], "PATH": str(system)}
    completed = subprocess.run(
        [str(binaries / "sunny-mcp.exe"), "--configuration-contract"],
        capture_output=True,
        env=environment,
        timeout=20,
    )
    assert completed.returncode == 0, completed.stderr


def test_install_configure_run_and_uninstall_remove_exactly_what_was_installed(packages, operators):
    """A fresh user installs, configures and launches; uninstall keeps their workspace."""
    operators.client.parent.mkdir(parents=True)
    other = {"command": "other.exe", "args": ["--stdio"]}
    operators.client.write_text(json.dumps({"mcpServers": {"other": other}, "theme": "dark"}))
    _, installed, _ = operators.install(packages["a"])
    assert installed["current_files_valid"] and installed["previous"] is None
    _, configured, _ = operators.configure()
    assert configured["configured"]["workspace_directory"] == str(operators.workspace)
    document = json.loads(operators.client.read_text())
    assert document["mcpServers"]["other"] == other and document["theme"] == "dark"
    configuration = json.loads((operators.root / "configuration.json").read_text())
    assert configuration["client"] == {
        "transport": {"mode": "offline"},
        "workspace": {
            "path": str(operators.workspace / "workspace.sunny.json"),
            "recovery": "none",
        },
    }
    assert operators.initialize()["serverInfo"]["name"] == "sunny-mcp"
    (operators.workspace / "workspace.sunny.json").write_text("user work")
    _, removed, _ = operators.run("Uninstall")
    assert removed["retained"] == [str(operators.workspace)]
    assert not operators.root.exists()
    assert json.loads(operators.client.read_text()) == {
        "mcpServers": {"other": other},
        "theme": "dark",
    }
    assert (operators.workspace / "workspace.sunny.json").read_text() == "user work"
    operators.install(packages["a"])
    operators.configure()
    _, removed, _ = operators.run("Uninstall", "-RemoveWorkspace")
    assert removed["retained"] == [] and not operators.workspace.exists()
    assert not operators.root.exists()


def test_removing_the_workspace_keeps_other_files_of_its_folder(packages, operators):
    """A workspace may be configured in a folder that already holds the user's own music."""
    song = operators.workspace / "Takes" / "song.als"
    song.parent.mkdir(parents=True)
    song.write_text("my song")
    operators.install(packages["a"])
    operators.configure()
    server = operators.root / "versions" / operators.state()["current"]["id"] / "bin"
    path = operators.workspace / "workspace.sunny.json"
    lines = [
        {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2025-11-25"},
        },
        {
            "jsonrpc": "2.0",
            "id": 2,
            "method": "tools/call",
            "params": {"name": "workspace_save", "arguments": {"path": str(path)}},
        },
    ]
    completed = subprocess.run(
        [str(server / "sunny-mcp.exe")],
        input="".join(json.dumps(line) + "\n" for line in lines),
        capture_output=True,
        text=True,
        timeout=60,
        env=operators.environment,
    )
    assert completed.returncode == 0 and path.is_file(), completed.stdout + completed.stderr
    assert len(list(operators.workspace.iterdir())) > 2  # The history folder and the locks.
    foreign = operators.workspace / ("f" * 32)  # Named like a history, but of no known workspace.
    foreign.mkdir()
    (foreign / "ledger.json").write_text("other history")
    _, removed, _ = operators.run("Uninstall", "-RemoveWorkspace")
    assert removed["retained"] == [str(operators.workspace)]
    assert removed["workspace_removed"] is True
    assert song.read_text() == "my song"
    assert (foreign / "ledger.json").read_text() == "other history"
    assert sorted(entry.name for entry in operators.workspace.iterdir()) == ["Takes", "f" * 32]


def test_recovery_restores_a_bridge_whose_rollback_was_interrupted(packages, operators):
    """The library's own unfinished change is recovered, not only its recorded version."""
    library = operators.base / "User Library"
    library.mkdir()
    bridge = library / "Remote Scripts" / "Sunny"
    managed = library / "Remote Scripts" / ".sunny-managed"
    operators.install(packages["a"], "-UserLibraryPath", str(library))
    operators.install(packages["b"], action="Update")
    held = next(path for path in (managed / "previous").iterdir() if path.is_file())
    with held.open("rb"):  # An open file keeps its folder from being moved.
        code, _, error = operators.run("Rollback", check=False)
        assert code == 1, error
    _, recovered, _ = operators.run("Recover")
    assert recovered["pending"] is None
    assert recovered["current"]["package_sha256"] == packages["b"][1]
    assert recovered["user_library_bridges"] == {
        "active": packages["b"][1],
        "previous": packages["a"][1],
        "pending": False,
    }
    assert (bridge / "source.sha256").is_file()
    _, rolled, _ = operators.run("Rollback")
    assert rolled["current"]["package_sha256"] == packages["a"][1]
    operators.run("Uninstall")
    assert not bridge.exists()


def test_configure_refuses_foreign_entries_and_synchronized_workspaces(packages, operators):
    """Neither a user's own 'sunny' entry nor a OneDrive workspace is overwritten or used."""
    operators.install(packages["a"])
    operators.client.parent.mkdir(parents=True)
    foreign = json.dumps({"mcpServers": {"sunny": {"command": "mine.exe"}}})
    operators.client.write_text(foreign)
    code, _, error = operators.configure(check=False)
    assert code == 1 and "did not write" in error and operators.client.read_text() == foreign
    operators.client.unlink()
    operators.environment["OneDrive"] = str(operators.base / "OneDrive")
    code, _, error = operators.run(
        "Configure",
        "-WorkspaceDirectory",
        str(operators.base / "OneDrive" / "Sunny"),
        "-ClientConfigPath",
        str(operators.client),
        check=False,
    )
    assert code == 1 and "OneDrive" in error and not operators.client.exists()
    assert not (operators.base / "OneDrive").exists()
    operators.run("Uninstall")


def test_update_and_rollback_switch_server_and_paired_bridge_together(packages, operators):
    """The current pointer and the User Library bridge move as one unit."""
    library = operators.base / "User Library"
    library.mkdir()
    bridge = library / "Remote Scripts" / "Sunny"
    _, first, _ = operators.install(packages["a"], "-UserLibraryPath", str(library))
    operators.configure()
    library_state = library / "Remote Scripts" / ".sunny-managed" / "state.json"

    def library_active():
        return json.loads(library_state.read_text())["active"]["manifest_sha256"]

    assert library_active() == packages["a"][1]
    assert (bridge / "source.sha256").read_text().strip() == first["current"][
        "bridge_source_sha256"
    ]
    _, updated, _ = operators.install(packages["b"], action="Update")
    assert updated["current"]["package_sha256"] == packages["b"][1]
    assert updated["previous"]["package_sha256"] == packages["a"][1]
    assert library_active() == packages["b"][1]
    assert operators.initialize()["serverInfo"]["name"] == "sunny-mcp"
    _, rolled, _ = operators.run("Rollback")
    assert rolled["current"]["package_sha256"] == packages["a"][1]
    assert rolled["previous"]["package_sha256"] == packages["b"][1]
    assert library_active() == packages["a"][1]
    assert sorted(path.name for path in (operators.root / "versions").iterdir()) == sorted(
        [rolled["current"]["id"], rolled["previous"]["id"]]
    )
    launcher = operators.root / "SunnyClient.ps1"
    assert sha256(launcher) == operators.state()["launcher_sha256"]
    # OneDrive marks the folders that it syncs read-only; a User Library is often inside it.
    for folder in (library / "Remote Scripts" / ".sunny-managed", operators.root / "versions"):
        folder.chmod(stat.S_IREAD)
        assert folder.stat().st_file_attributes & stat.FILE_ATTRIBUTE_READONLY
    _, removed, _ = operators.run("Uninstall")
    assert removed["retained"] == [str(operators.workspace)]
    assert not bridge.exists() and not (library / "Remote Scripts" / ".sunny-managed").exists()
    assert not operators.root.exists()


def test_checksum_and_content_failures_leave_the_current_version_in_service(
    packages, operators, tmp_path
):
    """A wrong checksum changes nothing; a corrupt entry is discarded before activation."""
    operators.install(packages["a"])
    operators.configure()
    before = operators.state()
    archive, _ = packages["b"]
    code, _, error = operators.install((archive, "0" * 64), check=False)
    assert code == 1 and "checksum mismatch" in error
    corrupt = tmp_path / "corrupt.zip"
    with zipfile.ZipFile(archive) as source, zipfile.ZipFile(corrupt, "w") as target:
        for item in source.infolist():
            data = source.read(item)
            if item.filename.endswith("/bin/sunny-mcp.exe"):
                data = data[:-1] + bytes([data[-1] ^ 1])  # Same size, different bytes.
            target.writestr(item, data)
    code, _, error = operators.install((corrupt, sha256(corrupt)), check=False)
    assert code == 1 and "checksum mismatch" in error
    assert operators.state() == before
    assert not (operators.root / "staging").exists()
    assert sorted(p.name for p in (operators.root / "versions").iterdir()) == [
        before["current"]["id"]
    ]
    assert operators.initialize()["serverInfo"]["name"] == "sunny-mcp"
    operators.run("Uninstall")


def test_interrupted_update_keeps_previous_usable_and_next_install_recovers(
    packages, operators, tmp_path
):
    """Killing the operator mid-copy leaves the recorded version in service."""
    operators.install(packages["a"])
    operators.configure()
    large = repackage(
        packages["a"][0], tmp_path, "large", {"operator/padding.bin": bytes(384 << 20)}
    )
    process = subprocess.Popen(
        operators.command(
            ROOT / "tools" / "windows" / "Sunny.ps1",
            "-Native",
            "-Action",
            "Update",
            "-InstallRoot",
            str(operators.root),
            "-Package",
            str(large[0]),
            "-ExpectedPackageSHA256",
            large[1],
        ),
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        env=operators.environment,
    )
    deadline = time.monotonic() + 120
    staging = operators.root / "staging"
    while not list(staging.glob("*/operator/padding.bin")):
        assert process.poll() is None, "the update finished before it could be interrupted"
        assert time.monotonic() < deadline
        time.sleep(0.005)
    process.kill()
    process.wait(timeout=10)
    interrupted = operators.state()
    assert interrupted["current"]["package_sha256"] == packages["a"][1]
    assert interrupted["pending"]["phase"] == "prepared"
    assert operators.initialize()["serverInfo"]["name"] == "sunny-mcp"
    _, status, _ = operators.run("Status")
    assert status["current_files_valid"] and status["pending"]["operation"] == "install"
    _, updated, _ = operators.install(packages["b"], action="Update")
    assert updated["pending"] is None and updated["current"]["package_sha256"] == packages["b"][1]
    assert not staging.exists()
    assert sorted(p.name for p in (operators.root / "versions").iterdir()) == sorted(
        [updated["current"]["id"], updated["previous"]["id"]]
    )
    operators.run("Uninstall")
    assert not operators.root.exists()
