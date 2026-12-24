"""Build native Windows packages and drive their PowerShell 7 operators in temporary roots.

Every operator call names its install root, workspace and MCP client file, and its
LOCALAPPDATA/APPDATA point into the same temporary tree, so no default can reach the
real per-user installation or a real client configuration.
"""

from __future__ import annotations

import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import zipfile
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[2]
SCRIPTS = ROOT / "tools" / "windows"
AMBIGUOUS = (
    "SUNNY_CONFIG_PATH",
    "SUNNY_ABLETON_HOST",
    "SUNNY_TCP_PORT",
    "SUNNY_WORKSPACE_PATH",
    "SUNNY_WORKSPACE_RECOVERY",
    "SUNNY_BIND_HOST",
)


def build_directory() -> Path:
    """Select the build tree that produced the server under test."""
    configured = os.environ.get("SUNNY_MCP_BINARY")
    directory = Path(configured).parent if configured else ROOT / ".bin"
    if not (directory / "CMakeCache.txt").is_file() or not (directory / "sunny-mcp.exe").is_file():
        pytest.skip("A configured Windows build with sunny-mcp.exe is required")
    return directory


def _cache(directory: Path, name: str) -> str:
    match = re.search(
        rf"^{name}:[A-Z]+=(.*)$", (directory / "CMakeCache.txt").read_text(), re.MULTILINE
    )
    return match.group(1) if match else ""


def make_package(output: Path, label: str) -> tuple[Path, str]:
    """Run the packaging script exactly as the sunny-windows-package target does."""
    build = build_directory()
    dumpbin = _cache(build, "SUNNY_DUMPBIN")
    if not dumpbin or not Path(dumpbin).is_file():
        pytest.skip("The build was not configured with dumpbin or llvm-readobj")
    version = re.search(
        r"project\(\s*Sunny\s+VERSION\s+([0-9.]+)", (ROOT / "CMakeLists.txt").read_text()
    )
    assert version
    bridge = (build / "remote_script" / "Sunny" / "source.sha256").read_text().strip()
    completed = subprocess.run(
        [
            shutil.which("cmake") or "cmake",
            f"-DSUNNY_BUILD_DIR={build}",
            f"-DSUNNY_SOURCE_DIR={ROOT}",
            f"-DSUNNY_OUTPUT_DIR={output}",
            f"-DSUNNY_VERSION={version.group(1)}",
            f"-DSUNNY_BRIDGE_SOURCE_SHA256={bridge}",
            f"-DSUNNY_DUMPBIN={dumpbin}",
            f"-DSUNNY_PACKAGE_LABEL={label}",
            "-P",
            str(ROOT / "cmake" / "MakeWindowsPackage.cmake"),
        ],
        capture_output=True,
        text=True,
        timeout=300,
    )
    assert completed.returncode == 0, completed.stdout + completed.stderr
    (archive,) = output.glob(f"*-{label}-windows-x64.zip")
    return archive, sha256(archive)


def sha256(path: Path) -> str:
    """Hash a file independently of the operators under test."""
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        while block := stream.read(1 << 20):
            digest.update(block)
    return digest.hexdigest()


def repackage(
    source: Path, output: Path, label: str, extra: dict[str, bytes], committed: bool = False
) -> tuple[Path, str]:
    """Write a new valid package from another one plus extra files, with its own manifest.

    ``committed`` states a committed source, as a release build does, when the checkout
    under test still has edits. It changes the identity only, never the packaged bytes.
    """
    with zipfile.ZipFile(source) as archive:
        top = archive.namelist()[0].split("/")[0]
        manifest = json.loads(archive.read(top + "/package.json"))
        payload = {
            name[len(top) + 1 :]: archive.read(name)
            for name in archive.namelist()
            if not name.endswith("/") and name != top + "/package.json"
        }
    identity = re.sub(r"-[a-z0-9]+-windows-x64$", f"-{label}-windows-x64", top)
    if committed:
        identity = identity.replace("-modified", "")
        manifest["source"]["modified"] = False
    payload.update(extra)
    manifest["package"]["id"] = identity
    manifest["files"] = [
        {"path": name, "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}
        for name, data in sorted(payload.items())
    ]
    path = output / (identity + ".zip")
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for name, data in payload.items():
            archive.writestr(identity + "/" + name, data)
        archive.writestr(identity + "/package.json", json.dumps(manifest, indent=1))
    return path, sha256(path)


def pe_imports(path: Path) -> set[str]:
    """Read the import and delay-import DLL names of a PE32+ image."""
    data = path.read_bytes()
    header = struct.unpack_from("<I", data, 0x3C)[0]
    assert data[header : header + 4] == b"PE\0\0"
    count = struct.unpack_from("<H", data, header + 6)[0]
    optional_size = struct.unpack_from("<H", data, header + 20)[0]
    optional = header + 24
    assert struct.unpack_from("<H", data, optional)[0] == 0x20B, "expected PE32+"
    sections = [
        struct.unpack_from("<8sIIII", data, optional + optional_size + 40 * index)
        for index in range(count)
    ]

    def offset(rva: int) -> int:
        for _, size, address, raw_size, raw in sections:
            if address <= rva < address + max(size, raw_size):
                return rva - address + raw
        raise ValueError(f"RVA {rva:#x} is outside every section")

    def text(rva: int) -> str:
        start = offset(rva)
        return data[start : data.index(b"\0", start)].decode("ascii").lower()

    names = set()
    for directory, width, field in ((1, 20, 3), (13, 32, 1)):
        rva = struct.unpack_from("<I", data, optional + 112 + 8 * directory)[0]
        if not rva:
            continue
        cursor = offset(rva)
        while any(entry := struct.unpack_from("<" + "I" * (width // 4), data, cursor)):
            names.add(text(entry[field]))
            cursor += width
    return names


class Operators:
    """Run the packaged lifecycle scripts with every location inside one temporary tree."""

    def __init__(self, base: Path):
        """Lay out a disposable install root, user folders and client configuration."""
        shell = shutil.which("pwsh")
        if shell is None:
            pytest.skip("PowerShell 7 (pwsh) is required for the native lifecycle")
        self.shell = shell
        self.base = base
        self.root = base / "Programs" / "Sunny"
        self.workspace = base / "Workspaces" / "Default"
        self.client = base / "Roaming" / "Claude" / "claude_desktop_config.json"
        self.environment = {k: v for k, v in os.environ.items() if k not in AMBIGUOUS}
        self.environment.update(LOCALAPPDATA=str(base / "Local"), APPDATA=str(base / "Roaming"))
        for name in ("OneDrive", "OneDriveConsumer", "OneDriveCommercial"):
            self.environment.pop(name, None)

    def command(self, script: Path, *arguments: str) -> list[str]:
        """Return the literal PowerShell 7 command for one operator call."""
        return [
            self.shell,
            "-NoLogo",
            "-NoProfile",
            "-NonInteractive",
            "-File",
            str(script),
            *arguments,
        ]

    def run(self, action: str, *arguments: str, check: bool = True, script: Path | None = None):
        """Run Sunny.ps1 -Native and return (exit code, parsed JSON or None, stderr)."""
        completed = subprocess.run(
            self.command(
                script or SCRIPTS / "Sunny.ps1",
                "-Native",
                "-Action",
                action,
                "-InstallRoot",
                str(self.root),
                *arguments,
            ),
            capture_output=True,
            text=True,
            timeout=300,
            env=self.environment,
        )
        value = json.loads(completed.stdout) if completed.stdout.strip() else None
        if check:
            assert completed.returncode == 0, completed.stdout + completed.stderr
        return completed.returncode, value, completed.stderr

    def install(
        self, package: tuple[Path, str], *arguments: str, action: str = "Install", check=True
    ):
        """Install or update from a package and its separately known checksum."""
        archive, digest = package
        return self.run(
            action,
            "-Package",
            str(archive),
            "-ExpectedPackageSHA256",
            digest,
            *arguments,
            check=check,
        )

    def configure(self, *arguments: str, check: bool = True):
        """Write the runtime configuration and the MCP client entry into the temporary tree."""
        return self.run(
            "Configure",
            "-WorkspaceDirectory",
            str(self.workspace),
            "-ClientConfigPath",
            str(self.client),
            *arguments,
            check=check,
        )

    def state(self) -> dict:
        """Read the installed state independently of the operators."""
        return json.loads((self.root / "state.json").read_text(encoding="utf-8-sig"))

    def entry(self) -> list[str]:
        """Return the MCP client's command for the configured server."""
        server = json.loads(self.client.read_text())["mcpServers"]["sunny"]
        return [server["command"], *server["args"]]

    def initialize(self, timeout: float = 60) -> dict:
        """Start the configured entry over real pipes and complete one MCP initialize."""
        request = {
            "jsonrpc": "2.0",
            "id": 1,
            "method": "initialize",
            "params": {"protocolVersion": "2025-11-25"},
        }
        completed = subprocess.run(
            self.entry(),
            input=json.dumps(request) + "\n",
            capture_output=True,
            text=True,
            timeout=timeout,
            env=self.environment,
        )
        assert completed.returncode == 0, completed.stderr
        return json.loads(completed.stdout.splitlines()[0])["result"]
