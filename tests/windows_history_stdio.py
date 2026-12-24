"""Exercise save, recovery and refusal across independent offline MCP sessions."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
from ctypes import POINTER, byref, c_void_p, c_wchar_p, windll, wstring_at
from ctypes.wintypes import DWORD
from pathlib import Path


def access(path: Path) -> str:
    """Read the literal access list Windows holds for one file or directory."""
    with tempfile.TemporaryDirectory() as d:
        saved = Path(d) / "access"
        subprocess.run(["icacls", path, "/save", saved], check=True, capture_output=True)
        return saved.read_text("utf-16-le").splitlines()[1]


def canonical(sddl: str) -> str:
    """Spell an access list as Windows does.

    Windows names well-known accounts such as the built-in Administrator by
    alias rather than by SID.
    """
    advapi, descriptor, text = windll.advapi32, c_void_p(), c_wchar_p()
    advapi.ConvertStringSecurityDescriptorToSecurityDescriptorW.argtypes = [
        c_wchar_p,
        DWORD,
        POINTER(c_void_p),
        c_void_p,
    ]
    advapi.ConvertSecurityDescriptorToStringSecurityDescriptorW.argtypes = [
        c_void_p,
        DWORD,
        DWORD,
        POINTER(c_wchar_p),
        c_void_p,
    ]
    dacl = 4  # DACL_SECURITY_INFORMATION
    assert advapi.ConvertStringSecurityDescriptorToSecurityDescriptorW(
        sddl, 1, byref(descriptor), None
    )
    try:
        assert advapi.ConvertSecurityDescriptorToStringSecurityDescriptorW(
            descriptor, 1, dacl, byref(text), None
        )
        try:
            return wstring_at(text)
        finally:
            windll.kernel32.LocalFree(text)
    finally:
        windll.kernel32.LocalFree(descriptor)


def exercise(exe: Path) -> None:
    """Use only the public tools, independent processes and literal files."""

    def calls(*tools):
        env = {k: v for k, v in os.environ.items() if not k.startswith("SUNNY_")}
        # Keep all child paths inside this disposable user profile.
        for key in ("USERPROFILE", "HOME", "APPDATA", "LOCALAPPDATA", "TEMP", "TMP"):
            env[key] = d
        requests = [
            dict(
                jsonrpc="2.0", id=1, method="initialize", params=dict(protocolVersion="2025-11-25")
            ),
            dict(jsonrpc="2.0", method="notifications/initialized"),
        ]
        for i, (name, path) in enumerate(tools, 2):
            requests.append(
                dict(
                    jsonrpc="2.0",
                    id=i,
                    method="tools/call",
                    params=dict(name=name, arguments=dict(path=str(path)) if path else {}),
                )
            )
        p = subprocess.run(
            [exe],
            input="".join(json.dumps(r) + "\n" for r in requests),
            cwd=d,
            capture_output=True,
            text=True,
            timeout=15,
            env=env,
            check=True,
        )
        results = []
        for line in p.stdout.splitlines():
            r = json.loads(line)
            if r.get("id", 0) >= 2:
                data = json.loads(r["result"]["content"][0]["text"])
                assert r["id"] == 2 + len(results)
                results.append(data)
        assert len(results) == len(tools)
        return results

    with tempfile.TemporaryDirectory() as d:
        # Every new file here would otherwise inherit full access for everyone.
        subprocess.run(
            ["icacls", d, "/grant", "*S-1-1-0:(OI)(CI)F"], check=True, capture_output=True
        )
        user = subprocess.check_output(["whoami", "/user", "/fo", "csv", "/nh"], text=True)
        user = user.strip().split(",")[1].strip('"')
        path = Path(d) / "first.json"

        save = ("workspace_save", path)
        history = ("ordinary_clip_history", None)
        load = ("workspace_open", path)
        (result,) = calls(save)
        assert (
            result["success"]
            and result["committed"]
            and result["durability_confirmed"]
            and result["native_history_available"]
        )
        original = path.read_bytes()
        ns = json.loads(original)["native_realization"]["workspace_namespace"]
        ledger = path.parent / ns / "ledger.json"
        baseline = ledger.read_bytes()
        record = json.loads(baseline)
        assert (
            record["workspace_namespace"] == ns
            and record["attempts"] == []
            and record["ordinary_attempts"] == []
        )
        a, h, b = calls(load, history, save)
        assert a["success"] and a["native_namespace_durability_confirmed"]
        assert (
            h["success"]
            and h["workspace_namespace"] == ns
            and not h["mutation_dispatched"]
            and h["attempts"] == []
        )
        assert b["backup_updated"] and b["native_history_available"] and b["durability_confirmed"]
        assert path.with_name("first.json.bak").read_bytes() == original
        assert ledger.read_bytes() == baseline
        # POSIX writes these with mode 0600: only the user and the system's own
        # administrators may read them, whatever the folder grants.
        private = canonical(f"D:P(A;OICI;FA;;;{user})(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)")
        sidecar = path.with_name(".first.json.sunny-writer.lock")
        for file in (
            path,
            path.with_name("first.json.bak"),
            sidecar,
            ledger,
            ledger.parent / ".lock",
            ledger.parent,
        ):
            assert access(file) == private, (file, access(file))
        alias = path.parent / "linked"
        os.link(ledger, alias)
        a, h, b = calls(load, history, save)
        assert (
            not h["success"]
            and not b["native_history_available"]
            and alias.read_bytes() == ledger.read_bytes() == baseline
        )
        alias.unlink()
        ledger.rename(alias)
        a, h, b = calls(load, history, save)
        assert (
            not h["success"]
            and not b["native_history_available"]
            and not ledger.exists()
            and alias.read_bytes() == baseline
        )
        alias.rename(ledger)
        a, h, b = calls(load, history, save)
        assert h["success"] and b["native_history_available"] and ledger.read_bytes() == baseline

        def refused():
            _, inspected, saved = calls(load, history, save)
            assert not inspected["success"] and not inspected.get("mutation_dispatched", False)
            assert not saved["native_history_available"]
            assert path.read_bytes() == original

        def recovered():
            opened, inspected, saved = calls(load, history, save)
            assert opened["success"] and inspected["success"] and saved["native_history_available"]
            assert not inspected["mutation_dispatched"] and ledger.read_bytes() == baseline

        lock = ledger.parent / ".lock"
        with lock.open("r+b"):  # Another holder that could write
            refused()
        with lock.open("rb"), ledger.open("rb"):  # A backup tool only reads
            recovered()
        recovered()
        os.link(lock, alias)
        refused()
        alias.unlink()
        recovered()
        for target in (ledger, lock, ledger.parent):
            target.rename(alias)
            target.symlink_to(alias, target_is_directory=alias.is_dir())
            try:
                refused()
            finally:
                target.unlink()
                alias.rename(target)
            recovered()

        for corrupt in (b"{", b"{}", baseline + b"{}"):
            ledger.write_bytes(corrupt)
            refused()
            assert ledger.read_bytes() == corrupt
            ledger.write_bytes(baseline)
            recovered()

        # Stopped-writer backup: lose everything, then restore the copied folder.
        with tempfile.TemporaryDirectory() as elsewhere:
            archive = Path(elsewhere) / "archive"
            shutil.copytree(d, archive)
            shutil.rmtree(ledger.parent)
            path.unlink()
            shutil.copytree(archive, d, dirs_exist_ok=True)
        recovered()


if __name__ == "__main__":
    if not __debug__:
        raise RuntimeError("Expected assertions")
    exercise(Path(sys.argv[1]).resolve(strict=True))
