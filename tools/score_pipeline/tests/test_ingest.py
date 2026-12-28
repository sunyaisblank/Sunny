import json
import sys
from pathlib import Path

import pytest

import fixtures as fx
from score_pipeline import ingest

FAKE = str(Path(__file__).with_name("fake_sunny.py"))


def setup(env):
    env.cfg["sunny"] = {
        "command": [sys.executable, FAKE, str(env.tmp / "calls.log")],
        "workspace": str(env.tmp / "workspace.json"),
        "env": {},
    }


def act(env):
    p = env.pipeline()
    return ingest.ingest(p, p.evaluate())


def test_only_accepted_items_are_sent_once_with_their_source(env):
    setup(env)
    env.put("a.musicxml", fx.musicxml(title="A"))
    env.put("b.mid", fx.midi())
    env.put("c.musicxml", fx.musicxml(title="C", step="D"), None)  # rights unknown
    env.put("d.pdf", fx.pdf_bytes(fx.printed()))  # a scan nobody has reviewed
    env.put("e.musicxml", fx.musicxml(title="REFUSE me", step="E"))
    env.run()
    totals = act(env)
    assert (totals["accepted"], totals["added"], len(totals["refused_by_sunny"])) == (3, 2, 1)
    saved = json.loads((env.tmp / "workspace.json").read_text())
    assert len(saved["composers"]) == 1 and saved["composers"][0]["death_year"] == 1900
    for work in saved["works"]:
        meta = work["metadata"]
        assert (
            "rights: cc0" in meta["source_description"]
            and "confidence:" in meta["source_description"]
        )
        assert any(t.startswith("sp:") for t in meta["tags"])
    again = act(env)
    assert (again["added"], again["already_present"]) == (0, 2)
    assert len(json.loads((env.tmp / "workspace.json").read_text())["works"]) == 2


def test_an_accepted_scan_says_it_was_read_by_machine(env):
    setup(env)
    env.put("d.pdf", fx.pdf_bytes(fx.printed()))
    report = env.run()
    ((uid, unit),) = report["units"].items()
    env.pipeline().store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    assert act(env)["added"] == 1
    meta = json.loads((env.tmp / "workspace.json").read_text())["works"][0]["metadata"]
    assert "machine reading accepted by a reviewer" in meta["source_description"]


def test_batches_fit_the_request_line(env, monkeypatch):
    setup(env)
    for n in range(5):
        env.put(f"{n}.musicxml", fx.musicxml(bars=20, title=f"T{n}"))
    env.run()
    monkeypatch.setattr(ingest, "BATCH_BYTES", 12000)
    totals = act(env)
    assert totals["batches"] > 1 and totals["added"] == 5


def test_a_work_too_large_to_send_is_reported(env, monkeypatch):
    setup(env)
    env.put("a.musicxml", fx.musicxml(bars=20))
    env.run()
    monkeypatch.setattr(ingest, "BATCH_BYTES", 2000)
    assert "too large" in act(env)["unsendable"][0]["reason"]


def test_without_a_workspace_nothing_is_sent(env):
    env.put("a.musicxml", fx.musicxml())
    env.run()
    with pytest.raises(ingest.ServerError, match="workspace"):
        act(env)


def test_dry_run_writes_the_batches(env):
    env.put("a.musicxml", fx.musicxml())
    report = env.run()
    p = env.pipeline()
    assert ingest.dry_run(p, report)["batches"] == 1
    assert json.loads((env.tmp / "work" / "batches" / "batch-001.json").read_text())["works"][0][
        "musicxml"
    ]
