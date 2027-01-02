"""A score with bars the pipeline made is never accepted; a person's corrected score can be.

Two part books: the violin has six bars and the cello five, so the join must pad the cello and
cannot show the parts to be in step.
"""

import json
import sys
from pathlib import Path

import pytest

import fixtures as fx
from score_pipeline import hold, ingest, joining, mxml, review

FAKE = str(Path(__file__).with_name("fake_sunny.py"))
REST = "<note><rest/><duration>4</duration><voice>1</voice></note>"


def note(step):
    return (
        f"<note><pitch><step>{step}</step><octave>4</octave></pitch><duration>4</duration></note>"
    )


def score(*parts) -> bytes:
    """One part per list of bar contents."""
    listed = "".join(
        f'<score-part id="P{n}"><part-name>{name}</part-name></score-part>'
        for n, name in enumerate(("violin", "cello")[: len(parts)], 1)
    )
    head = (
        "<attributes><divisions>1</divisions><time><beats>4</beats><beat-type>4</beat-type></time>"
        "</attributes>"
    )
    body = "".join(
        f'<part id="P{n}">'
        + "".join(
            f'<measure number="{i}">{head if i == 1 else ""}{content}</measure>'
            for i, content in enumerate(bars, 1)
        )
        + "</part>"
        for n, bars in enumerate(parts, 1)
    )
    return (
        f'<score-partwise version="4.0"><part-list>{listed}</part-list>{body}</score-partwise>'
    ).encode()


VIOLIN = [note("E")] * 6


def sets(env, violin=VIOLIN, cello=None):
    env.cfg["sunny"] = {
        "command": [sys.executable, FAKE, str(env.tmp / "calls.log")],
        "workspace": str(env.tmp / "workspace.json"),
        "env": {},
    }
    for name, bars in (("violin", violin), ("cello", cello or [note("C")] * 5)):
        env.put(f"{name}.musicxml", score(bars), dict(fx.RECORD, part_of="Duo", part=name, order=1))
    ((uid, unit),) = env.run()["units"].items()
    return uid, unit


def now(env, uid):
    return env.pipeline().evaluate()["units"][uid]


def sent(env):
    p = env.pipeline()
    report = p.evaluate()
    assert ingest.dry_run(p, report)["prepared"] == ingest.ingest(p, report)["added"]
    saved = env.tmp / "workspace.json"
    return json.loads(saved.read_text())["works"] if saved.exists() else []


def upload(env, uid, data, rests=""):
    web = review.Review(env.pipeline())
    fields = dict(token=web.token, unit=uid, action="replace", reviewer="R", rests=rests)
    web.decide(fields, data)
    return now(env, uid)


def accept(env, uid):
    web = review.Review(env.pipeline())
    sha = web.report["units"][uid]["sha"]
    web.decide(dict(token=web.token, unit=uid, action="accept", reviewer="R", sha=sha), None)
    return now(env, uid)


def test_a_padded_score_is_refused_by_every_route_and_says_where(env):
    uid, unit = sets(env)
    assert unit["outcome"] == "REVIEW"
    for text in ("violin: page 1", "cello: page 1", "score bars 1-6", "upload"):
        assert text in unit["reason"], text
    with pytest.raises(ValueError, match="not accepted"):
        accept(env, uid)
    page = review.Review(env.pipeline()).unit(uid)
    assert "value='accept'" not in page and "name='rests'" in page
    # a record written straight into the ledger, as an earlier version would have left it
    env.pipeline().store.record("accept", "Earlier", unit=uid, sha=unit["sha"])
    assert now(env, uid)["outcome"] == "REVIEW"
    assert env.run()["units"][uid]["outcome"] == "REVIEW"  # run again
    assert sent(env) == []


def test_saving_the_reading_again_is_not_a_correction(env):
    uid, _ = sets(env)
    data = env.pipeline().store.path("readings", uid + ".musicxml").read_bytes()
    assert b'<measure number="6"/>' in data  # the bar put in
    # unchanged, and as an editor saves it: with a rest in the empty bar, even one stated to be real
    filled = data.replace(
        b'<measure number="6"/>', f'<measure number="6">{REST}</measure>'.encode()
    )
    for again in (data, filled):
        unit = upload(env, uid, again, rests="cello: 6")
        assert unit["outcome"] == "REVIEW"
        with pytest.raises(ValueError, match="not accepted"):
            accept(env, uid)
    assert sent(env) == []


def test_a_corrected_file_with_an_empty_bar_left_is_refused(env):
    uid, _ = sets(env)
    unit = upload(env, uid, score(VIOLIN, [note("G")] * 5 + [""]))
    assert unit["outcome"] == "REVIEW" and "cello: 6" in unit["reason"]
    assert sent(env) == []


def test_a_corrected_file_is_accepted_and_sent(env):
    uid, _ = sets(env)
    upload(env, uid, score(VIOLIN, [note("C")] * 4 + [note("G"), note("C")]))
    assert accept(env, uid)["outcome"] == "ACCEPTED"
    assert len(sent(env)) == 1


def test_a_rest_is_accepted_once_the_person_states_it(env):
    uid, _ = sets(env)
    corrected = score(VIOLIN, [note("C")] * 3 + [REST, REST, note("C")])
    for stated in ("", "cello: 4"):
        unit = upload(env, uid, corrected, rests=stated)
        assert unit["outcome"] == "REVIEW" and "cello: 4-5" in unit["reason"]
        assert sent(env) == []
    upload(env, uid, corrected, rests="cello: 4-5")
    assert accept(env, uid)["outcome"] == "ACCEPTED"
    assert len(sent(env)) == 1


def test_an_older_replacement_record_does_not_let_silence_in(env):
    uid, _ = sets(env)
    store = env.pipeline().store
    data = score(VIOLIN, [note("C")] * 5 + [REST])
    sha = store.keep_replacement(uid, data)
    store.record("replace", "Earlier", unit=uid, sha=sha)  # no statement about rests
    store.record("accept", "Earlier", unit=uid, sha=now(env, uid)["sha"])
    assert now(env, uid)["outcome"] == "REVIEW"
    assert sent(env) == []


def test_a_score_with_empty_bars_queued_as_its_own_file_is_not_accepted(env):
    env.put("padded.musicxml", score(VIOLIN, [note("C")] * 5 + [""]))
    ((_, unit),) = env.run()["units"].items()
    assert unit["outcome"] == "REVIEW" and "cello: 6" in unit["reason"]


def test_a_fully_joined_score_is_unaffected(env):
    # two marks: both parts change metre at bar 3, and every bar is there
    three = "<attributes><time><beats>3</beats><beat-type>4</beat-type></time></attributes>"
    violin = [note("E")] * 2 + [three + note("E")] + [note("E")] * 3
    cello = [note("C")] * 2 + [three + note("C")] + [note("C")] * 3
    env.cfg["sunny"] = {}
    for name, bars in (("violin", violin), ("cello", cello)):
        env.put(f"{name}.musicxml", score(bars), dict(fx.RECORD, part_of="Duo", part=name))
    ((_, unit),) = env.run()["units"].items()
    assert unit["outcome"] == "ACCEPTED" and not unit["blocked"]


# ---- stretches a person finds to be in step already ------------------------------------------------
def pitch(step, alter=0):
    changed = f"<alter>{alter}</alter>" if alter else ""
    return (
        f"<note><pitch><step>{step}</step>{changed}<octave>4</octave></pitch>"
        "<duration>4</duration></note>"
    )


# every bar is there; the parts clash by a semitone bar after bar and would agree one bar apart,
# so the harmony check cannot pass them although nothing is wrong with the file
CLASH = dict(violin=[pitch("C"), pitch("C", 1)] * 3, cello=[pitch("C", 1), pitch("C")] * 3)


def state(env, uid, ticked=None, reviewer="R", sha=None):
    web = review.Review(env.pipeline())
    unit = web.report["units"][uid]
    count = len(unit["held"]["stretches"]) if ticked is None else ticked
    fields = dict(
        token=web.token, unit=uid, action="in_step", reviewer=reviewer, sha=sha or unit["sha"]
    )
    fields.update({f"stretch{n}": "on" for n in range(count)})
    web.decide(fields, None)
    return now(env, uid)


def test_stretches_stated_to_be_in_step_can_be_accepted_without_a_change(env):
    uid, unit = sets(env, **CLASH)
    assert unit["outcome"] == "REVIEW" and "score bars 1-6" in unit["reason"]
    page = review.Review(env.pipeline()).unit(uid)
    assert "value='in_step'" in page and "name='stretch0' required> score bars 1-6" in page
    assert "value='accept'" not in page
    assert state(env, uid)["outcome"] == "REVIEW"  # a statement is not yet an acceptance
    assert accept(env, uid)["outcome"] == "ACCEPTED"
    assert len(sent(env)) == 1
    (record,) = [d for d in env.pipeline().store.about_unit(uid) if d["action"] == "in_step"]
    assert record["reviewer"] == "R" and record["sha"] == unit["sha"]
    assert "score bars 1-6" in record["stretches"][0]


def test_saving_an_in_step_reading_again_states_nothing(env):
    uid, _ = sets(env, **CLASH)
    data = env.pipeline().store.path("readings", uid + ".musicxml").read_bytes()
    assert upload(env, uid, data)["outcome"] == "REVIEW"
    with pytest.raises(ValueError, match="not accepted"):
        accept(env, uid)
    assert sent(env) == []


def test_a_statement_holds_only_for_the_score_it_was_made_about(env):
    uid, unit = sets(env, **CLASH)
    state(env, uid)
    data = env.pipeline().store.path("readings", uid + ".musicxml").read_bytes()
    changed = data.replace(b"<part-name>violin</part-name>", b"<part-name>Violin</part-name>")
    assert changed != data
    later = upload(env, uid, changed)  # the same notes in another file
    assert later["sha"] != unit["sha"] and later["outcome"] == "REVIEW"
    with pytest.raises(ValueError, match="changed since"):
        state(env, uid, sha=unit["sha"])
    assert state(env, uid)["outcome"] == "REVIEW"
    assert accept(env, uid)["outcome"] == "ACCEPTED"


def test_a_statement_needs_every_stretch_and_a_name(env):
    uid, _ = sets(env, **CLASH)
    for bad in (dict(ticked=0), dict(reviewer=" ")):
        with pytest.raises(ValueError):
            state(env, uid, **bad)
    assert env.pipeline().store.about_unit(uid) == []
    assert now(env, uid)["outcome"] == "REVIEW"


def test_no_statement_stands_for_a_padded_score(env):
    uid, unit = sets(env)
    assert "value='in_step'" not in review.Review(env.pipeline()).unit(uid)
    with pytest.raises(ValueError, match="no statement"):
        state(env, uid)
    store = env.pipeline().store
    stretches = unit["held"]["stretches"]
    store.record("in_step", "R", unit=uid, sha=unit["sha"], stretches=stretches)
    assert now(env, uid)["outcome"] == "REVIEW"
    # nor with the empty bar filled in: the padded reading still needs a changed file
    data = store.path("readings", uid + ".musicxml").read_bytes()
    filled = data.replace(
        b'<measure number="6"/>', f'<measure number="6">{REST}</measure>'.encode()
    )
    upload(env, uid, filled, rests="cello: 6")
    with pytest.raises(ValueError, match="no statement"):
        state(env, uid)
    assert now(env, uid)["outcome"] == "REVIEW"
    assert sent(env) == []


def test_no_statement_stands_where_a_page_was_not_read():
    # both parts lost a page at the same place: the counts agree and no bar was put in
    root = mxml.parse(score([pitch("C")] * 2, [pitch("E")] * 2))
    parts = []
    for part in range(2):
        bars = joining.page_bars(root, "1")
        for bar in bars:
            bar.measures = [bar.measures[part]]
            bar.notes = [(0.0, 4.0, 0)]
        parts.append(bars + [joining.Gap("2", "not read")])
    held = hold.of_join(joining.join(parts, ["violin", "cello"]))
    assert held and not held["padded"] and not hold.may_state(held)
