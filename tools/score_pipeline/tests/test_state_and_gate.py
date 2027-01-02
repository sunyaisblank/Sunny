import json

import pytest

import fixtures as fx
from conftest import items, one
from score_pipeline import engines, pipeline, rights
from score_pipeline.config import Config


def snapshot(folder):
    return {
        p.relative_to(folder).as_posix(): p.read_bytes()
        for p in folder.rglob("*")
        if p.is_file() and p.suffix != ".lock"
    }


def test_a_rerun_repeats_nothing_and_gives_the_same_bytes(env):
    env.put("s.pdf", fx.pdf_bytes(fx.printed(seed=1), fx.text(), fx.printed(seed=2)))
    env.put("r.musicxml", fx.musicxml(step="G"))
    env.run()
    first, calls = snapshot(env.tmp / "work"), len(env.engine.calls())
    env.run()
    assert snapshot(env.tmp / "work") == first and len(env.engine.calls()) == calls == 2


def test_a_crash_in_the_middle_resumes(env, monkeypatch):
    env.put("s.pdf", fx.pdf_bytes(fx.printed(seed=1), fx.printed(seed=2), fx.printed(seed=3)))
    real, count = engines.run, []

    def dies(*args):
        count.append(1)
        if len(count) == 2:
            raise KeyboardInterrupt  # the process is stopped; nothing may catch and record it
        return real(*args)

    monkeypatch.setattr(engines, "run", dies)
    with pytest.raises(KeyboardInterrupt):
        env.run()
    half = env.pipeline().evaluate()
    assert one(half, "s.pdf")["outcome"] == "REVIEW"
    monkeypatch.setattr(engines, "run", real)
    report = env.run()
    assert len(env.engine.calls()) == 3 and len(items(report, "s.pdf")[0]["bars"]) == 12


def test_one_failing_file_does_not_stop_the_queue(env, monkeypatch):
    from score_pipeline import pages

    env.put("a.pdf", fx.pdf_bytes(fx.printed(seed=1)))
    env.put("b.musicxml", fx.musicxml())

    def boom(*a):
        raise MemoryError("boom")

    monkeypatch.setattr(pages, "examine", boom)
    report = env.run()
    assert (
        one(report, "a.pdf")["outcome"] == "REVIEW"
        and one(report, "b.musicxml")["outcome"] == "ACCEPTED"
    )


def test_pages_in_equal_pages_accounted(env):
    env.put("s.pdf", fx.pdf_bytes(fx.printed(), fx.text()))
    env.run()
    (page,) = (env.tmp / "work").rglob("pages/0002.json")
    data = json.loads(page.read_text())
    data["parts"] = []  # a page that yields nothing must be caught, not lost
    page.write_text(json.dumps(data))
    with pytest.raises(pipeline.InvariantError, match="accounted"):
        env.pipeline().evaluate()


def test_files_not_queued_are_listed(env):
    env.put("r.musicxml", fx.musicxml())
    env.records["missing.pdf"] = fx.RECORD
    env.put("s.mid", fx.midi())
    report = env.run()
    assert sorted(report["not_queued"].values()) == [
        "named in the source records but not found",
        "source records, not a score",
    ]
    env.put("missing.pdf", fx.pdf_bytes(fx.printed()))
    assert list(env.run()["not_queued"].values()) == ["source records, not a score"]


# ---- rights
def variant(**change):
    record = json.loads(json.dumps(fx.RECORD))
    for path, value in change.items():
        group, key = path.split("__")
        if value is None:
            del record[group][key]
        else:
            record[group][key] = value
    return record


@pytest.mark.parametrize(
    "change,status",
    [
        (dict(), "ok"),
        (dict(composer__died=1955), "ok"),
        (dict(composer__died=1956), "refused"),
        (dict(composer__died=None), "unknown"),
        (dict(composer__name=None), "unknown"),
        (dict(composer__basis=None), "unknown"),
        (dict(edition__rights=None), "unknown"),
        (dict(edition__rights="unknown"), "unknown"),
        (dict(edition__basis=None), "unknown"),
        (dict(edition__description=None), "unknown"),
        (dict(edition__rights="in_copyright"), "refused"),
    ],
)
def test_rights_rules(change, status):
    assert rights.check(variant(**change), Config.load())[0] == status


def test_unknown_rights_are_not_accepted_and_refused_rights_are_not_read(env):
    env.put("unknown.musicxml", fx.musicxml(step="D"), None)
    env.put("late.pdf", fx.pdf_bytes(fx.printed()), variant(composer__died=1970))
    report = env.run()
    assert one(report, "unknown.musicxml")["outcome"] == "REVIEW"
    assert one(report, "late.pdf")["outcome"] == "REFUSED" and env.engine.calls() == []


# ---- the gate
def scan(env, record=fx.RECORD):
    env.put("s.pdf", fx.pdf_bytes(fx.printed()), record)
    report = env.run()
    (uid,) = one(report, "s.pdf")["units"]
    return uid, report["units"][uid]


def test_a_scan_cannot_reach_accepted_without_a_review_record(env):
    uid, unit = scan(env)
    assert unit["outcome"] == "REVIEW"
    store = env.pipeline().store
    with pytest.raises(ValueError):
        store.record("accept", "  ", unit=uid, sha=unit["sha"])
    store.record("accept", "A Reviewer", unit=uid, sha="0" * 64)  # some other version
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "REVIEW"
    # a cached report that claims acceptance has no effect
    path = env.tmp / "work" / "units.json"
    data = json.loads(path.read_text())
    data[uid]["outcome"] = "ACCEPTED"
    path.write_text(json.dumps(data))
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "REVIEW"
    store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "ACCEPTED"


def test_no_state_of_a_scan_is_accepted_by_itself():
    for kind, state, replaced in [
        ("scan", s, r) for s in ("ok", "partial") for r in (False, True)
    ] + [("unread", "unread", False), ("nomusic", "unread", False), ("assembly", "ok", False)]:
        unit = dict(
            kind=kind,
            read_state=state,
            rights=("ok", ""),
            sha="a",
            replaced=replaced,
            flags=[],
            scanned=True,
            cls="text",
        )
        assert pipeline.decide(unit, [], "u")[0] != "ACCEPTED"


def test_replacing_the_score_withdraws_the_acceptance(env):
    uid, unit = scan(env)
    store = env.pipeline().store
    store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    store.record(
        "replace", "A Reviewer", unit=uid, sha=store.keep_replacement(uid, fx.musicxml(step="B"))
    )
    unit = env.pipeline().evaluate()["units"][uid]
    assert unit["outcome"] == "REVIEW" and unit["replaced"]
    store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "ACCEPTED"


def test_accepted_scan_still_needs_rights(env):
    uid, unit = scan(env, record=None)
    store = env.pipeline().store
    store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "REVIEW"
    store.record("rights", "A Reviewer", sha=unit["files"][0], record=fx.RECORD)
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "ACCEPTED"


def test_rejection_is_recorded(env):
    uid, _ = scan(env)
    env.pipeline().store.record("reject", "A Reviewer", unit=uid, note="wrong piece")
    report = env.pipeline().evaluate()
    assert (
        one(report, "s.pdf")["outcome"] == "REFUSED"
        and "wrong piece" in one(report, "s.pdf")["reason"]
    )


def test_a_record_cut_short_does_not_swallow_the_next_decision(env):
    uid, unit = scan(env)
    store = env.pipeline().store
    with open(store.path("decisions.jsonl"), "ab") as f:
        f.write(b'{"action": "rej')
    store.record("accept", "A Reviewer", unit=uid, sha=unit["sha"])
    assert [d["action"] for d in store.decisions()] == ["accept"]
    assert env.pipeline().evaluate()["units"][uid]["outcome"] == "ACCEPTED"
