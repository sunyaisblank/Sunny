import pytest
from lxml import etree

import fixtures as fx
from conftest import items, one
from score_pipeline import check, mxml, repair
from score_pipeline.common import Busy, file_lock


def test_a_score_written_before_a_hang_still_counts(env):
    env.cfg["engines"]["homr"] = env.engine.spec("write_then_hang", timeout=3)
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    assert items(env.run(), "s.pdf")[0]["read_state"] == "ok"


def test_success_is_the_output_file_not_the_exit_code(env):
    env.cfg["engines"]["homr"] = env.engine.spec("bad_exit")
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    assert items(env.run(), "s.pdf")[0]["read_state"] == "ok"
    assert len(env.engine.calls()) == 1


@pytest.mark.parametrize("mode", ["nothing", "junk"])
def test_retries_have_a_fixed_limit(env, mode):
    env.cfg["engines"]["homr"] = env.engine.spec(mode)
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    f = one(env.run(), "s.pdf")
    assert f["outcome"] == "UNREADABLE" and len(env.engine.calls()) == env.cfg["attempts"] == 3
    env.run()
    assert len(env.engine.calls()) == 3, "a rerun repeated a failed read"


def test_a_hanging_engine_is_killed(env):
    env.cfg["engines"]["homr"] = env.engine.spec("hang", timeout=2)
    env.cfg["attempts"] = 1
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    f = one(env.run(), "s.pdf")
    assert (
        f["outcome"] == "UNREADABLE" and "timed out" in f["reason"] and len(env.engine.calls()) == 1
    )


def test_a_missing_engine_concludes_nothing(env):
    good = env.cfg["engines"]["homr"]
    env.cfg["engines"]["homr"] = {"command": ["no-such-engine-here", "{input}"]}
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    f = one(env.run(), "s.pdf")
    assert f["outcome"] == "REVIEW" and "not installed" in f["reason"]
    env.cfg["engines"]["homr"] = good
    assert items(env.run(), "s.pdf")[0]["read_state"] == "ok"


def test_engine_gets_a_private_copy_and_original_is_kept(env):
    path = env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    before = path.read_bytes()
    env.run()
    assert path.read_bytes() == before and str(env.inbox) not in env.engine.calls()[0]
    work = env.tmp / "work"
    (original,) = work.rglob("original.musicxml")
    assert (original.parent / "repaired.musicxml").exists() and (
        original.parent / "repair.json"
    ).exists()


def two_parts(fifths_a, fifths_b):
    a = mxml.parse(fx.musicxml(fifths=fifths_a, step="F"))
    b = mxml.parse(fx.musicxml(fifths=fifths_b, step="F"))
    return mxml.combine_parts([a, b], ["a", "b"])


def test_key_disagreement_is_flagged_and_never_changed():
    root = two_parts(2, 0)
    report = repair.repair(root)
    assert [p.findtext(".//key/fifths") for p in root.findall("part")] == ["2", "0"]
    assert not any("key" in c and "read as" in c for b in report["bars"] for c in b["changes"])
    assert any("disagree on the key" in t for t in check.check(root)["bars"][1])
    assert not check.check(two_parts(1, 1))["bars"]


def test_wrong_bar_length_and_range_are_flagged():
    found = check.check(mxml.parse(fx.musicxml(duration=3)))
    assert "bar holds 3" in found["bars"][2][0]
    high = fx.musicxml().replace(b"<octave>4</octave>", b"<octave>9</octave>")
    assert "range" in check.check(mxml.parse(high))["bars"][1][0]


def test_repair_lists_each_change(env):
    # one bar of the four is a beat short: the repair must say what it did with it
    xml = fx.musicxml().replace(
        b'<measure number="2"><note><pitch><step>C</step><octave>4</octave></pitch><duration>4',
        b'<measure number="2"><note><pitch><step>C</step><octave>4</octave></pitch><duration>3',
    )
    assert xml != fx.musicxml()
    root = mxml.parse(xml)
    report = repair.repair(root)
    changed = [b for b in report["bars"] if b["state"] != "consistent"]
    assert changed and all(b["changes"] or b["doubts"] for b in changed)


def test_second_reader_marks_bars(env):
    xml = fx.musicxml().replace(b"<clef>", b"<staves>2</staves><clef>")
    env.engine.score.write_bytes(xml)
    env.cfg["engines"]["audiveris"] = env.engine.spec()
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    unit = items(env.run(), "s.pdf")[0]
    assert len(env.engine.calls()) == 2 and [b["second"] for b in unit["bars"]] == [True] * 4


def test_a_relative_work_folder_still_reaches_the_engine(env, monkeypatch):
    from score_pipeline.pipeline import Pipeline

    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    monkeypatch.chdir(env.tmp)
    report = Pipeline("rel-work", env.cfg).run(env.inbox)
    assert [u["read_state"] for u in report["units"].values()] == ["ok"]


def test_a_bar_padded_by_forward_is_doubtful():
    root = mxml.parse(fx.musicxml(bars=2))
    second = root.findall("part")[0].findall("measure")[1]
    note = second.find("note")
    note.find("duration").text = "2"
    note.find("type").text = "half"
    second.append(etree.fromstring(etree.tostring(note)))
    gap = etree.Element("forward")
    etree.SubElement(gap, "duration").text = "2"
    note.addprevious(gap)
    second.remove(note)
    states = repair.repair(root)["bars"]
    assert states[0]["state"] == "consistent"
    assert states[1]["state"] == "doubtful"
    assert any("no rest written" in d for d in states[1]["doubts"])


def test_a_held_lock_is_announced_once(tmp_path):
    said = []
    lock = tmp_path / "gpu.lock"
    with file_lock(lock), pytest.raises(Busy):
        with file_lock(lock, wait=2.5, waiting=lambda: said.append(1)):
            pass
    assert said == [1]
