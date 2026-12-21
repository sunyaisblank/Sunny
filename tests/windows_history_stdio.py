"""Exercise save, recovery and refusal across independent offline MCP sessions."""

import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path


def exercise(exe: Path, writer: bool) -> None:
    """Check only the authority granted by the selected native build."""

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
        path = Path(d) / "first.json"

        save = ("workspace_save", path)
        history = ("ordinary_clip_history", None)
        load = ("workspace_open", path)
        (result,) = calls(save)
        assert (
            result["success"]
            and result["committed"]
            and result["durability_confirmed"]
            and result["native_history_available"] == writer
        )
        original = path.read_bytes()
        ns = json.loads(original)["native_realization"]["workspace_namespace"]
        ledger = path.parent / ns / "ledger.json"
        if not writer:
            assert not ledger.exists()
            opened, inspected, saved = calls(load, history, save)
            assert opened["success"] and not opened["native_namespace_durability_confirmed"]
            assert not inspected["success"] and not saved["native_history_available"]
            assert saved["success"] and not ledger.exists()
            return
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
        with lock.open("rb"):
            refused()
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


if __name__ == "__main__":
    if not __debug__ or sys.argv[2] not in ("0", "1"):
        raise RuntimeError("Expected assertions and a binary history mode")
    exercise(Path(sys.argv[1]).resolve(strict=True), sys.argv[2] == "1")
