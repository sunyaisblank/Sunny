"""Joining part books. Each case states what happened to the music; the expected result follows from that.

The made-up quartet: in bar k every instrument plays the same major triad, and each bar's triad lies a
semitone above the last, so a part moved by a bar or two clashes with the others.
"""

from pathlib import Path

from lxml import etree

from score_pipeline import joining, repair

NAMES = ["violin 1", "violin 2", "viola", "cello"]
STEPS = [("C", 0), ("C", 1), ("D", 0), ("D", 1), ("E", 0), ("F", 0), ("F", 1), ("G", 0), ("G", 1)]
STEPS += [("A", 0), ("A", 1), ("B", 0)]


def note(semitone, chord):
    step, alter = STEPS[semitone % 12]
    return (
        ("<note><chord/>" if chord else "<note>")
        + f"<pitch><step>{step}</step><alter>{alter}</alter><octave>4</octave></pitch>"
        + "<duration>1</duration></note>"
    )


def bar(k, before="", after=""):
    notes = "".join(note(k + interval, interval > 0) for interval in (0, 4, 7))
    return f"<measure>{before}{notes}{after}</measure>"


def reading(bars, page="1"):
    root = etree.fromstring(
        f'<score-partwise><part id="P1">{"".join(bars)}</part></score-partwise>'
    )
    return joining.page_bars(root, page)


REPEAT = '<barline location="right"><repeat direction="backward"/></barline>'
DOUBLE = '<barline location="right"><bar-style>light-light</bar-style></barline>'
METRE = "<attributes><time><beats>{}</beats><beat-type>4</beat-type></time></attributes>"


def music(count=24, repeat_at=8):
    """The bars of one part: a repeat sign closes bar `repeat_at`."""
    return [bar(k, after=REPEAT if k == repeat_at - 1 else "") for k in range(count)]


def played(result, part):
    """Which bar of the music stands at each score bar of a part (None: left empty)."""
    return [
        None if row["sources"][part] is None else row["sources"][part].measures[0]
        for row in result["bars"]
    ]


def joined(result):
    return [k for k, row in enumerate(result["bars"]) if row["joined"]]


def test_whole_parts_join_at_every_bar():
    result = joining.join([reading(music()) for _ in NAMES], NAMES)
    assert joined(result) == list(range(24)) and not result["points"]
    assert result["anchors"] == 1


def test_a_lost_bar_leaves_only_its_own_stretch_for_review():
    parts = [music() for _ in NAMES]
    del parts[2][12]  # the viola's thirteenth bar was not read: after the repeat sign
    result = joining.join([reading(p) for p in parts], NAMES)
    assert joined(result) == list(range(8))
    assert len(result["bars"]) == 24  # the three whole parts keep every bar
    (point,) = result["points"]
    assert "bar counts differ" in point and "score bars 9-24" in point and "viola 1" in point
    assert played(result, 2)[-1] is None


def test_an_unread_page_is_a_gap_not_a_shorter_part():
    parts = [reading(music()) for _ in NAMES]
    cello = music()
    parts[3] = reading(cello[:12]) + [joining.Gap("2", "nothing read")] + reading(cello[18:], "3")
    result = joining.join(parts, NAMES)
    assert joined(result) == list(range(8))
    assert any("page 2 not read (nothing read)" in p for p in result["points"])
    # what follows the unread page is placed from the right: its last bar is the piece's last bar
    assert result["bars"][-1]["sources"][3].page == "3"
    assert [r["sources"][3] is None for r in result["bars"]][12:18] == [True] * 6


def test_equal_counts_that_hide_a_lost_and_a_repeated_bar_are_not_joined():
    parts = [music(40, repeat_at=40) for _ in NAMES]
    del parts[1][10]
    parts[1].insert(28, parts[1][28])  # counts are equal again; bars 11-29 are one early
    result = joining.join([reading(p) for p in parts], NAMES)
    assert not joined(result)
    assert any("violin 2 fits the other parts better" in p for p in result["points"])


def with_metre_change(part, at):
    """The part with 4/4 written at its third bar and a change to 3/4 at bar `at`."""
    for k, beats in ((2, 4), (at, 3)):
        part[k] = part[k].replace("<measure>", "<measure>" + METRE.format(beats))
    return part


def test_a_repeat_sign_read_a_bar_early_does_not_move_a_whole_part():
    # the marks cut every part into stretches of equal length, but the cello's sign stands a bar early
    parts = [[bar(k, after=REPEAT if k in (7, 27) else "") for k in range(36)] for _ in NAMES]
    parts[3] = [bar(k, after=REPEAT if k in (6, 26) else "") for k in range(36)]
    result = joining.join([reading(p) for p in parts], NAMES)
    assert not set(joined(result)) & set(range(7, 27))
    assert any("cello fits the other parts better" in p for p in result["points"])


def test_a_stretch_too_short_to_check_is_not_joined():
    parts = [music(24, repeat_at=2) for _ in NAMES]
    result = joining.join([reading(p) for p in parts], NAMES)
    assert joined(result) == list(range(2, 24))


def test_a_rest_written_out_short_of_its_number_keeps_its_stretch_for_review():
    rest = '<measure><note><rest measure="yes"/><duration>3</duration></note></measure>'
    opened = rest.replace(
        "<measure>",
        "<measure><attributes><measure-style><multiple-rest>5</multiple-rest></measure-style></attributes>",
    )
    parts = [music() for _ in NAMES]
    parts[0] = parts[0][:12] + [opened, rest, rest] + parts[0][15:]
    result = joining.join([reading(p) for p in parts], NAMES)
    assert joined(result) == list(range(8))
    assert any("a rest of 5 bars is written out as 3" in p for p in result["points"])


def test_the_same_mark_in_two_parts_at_different_bars_is_not_joined():
    # only two parts show the change, so it splits nothing, but one of them must be out of step
    parts = [music() for _ in NAMES]
    with_metre_change(parts[0], 16)
    with_metre_change(parts[3], 15)
    result = joining.join([reading(p) for p in parts], NAMES)
    assert joined(result) == list(range(8))
    assert any("change to 3/4 time at different bars" in p for p in result["points"])


def test_a_mark_all_parts_show_shows_where_the_bar_was_lost():
    parts = [with_metre_change(music(), 16) for _ in NAMES]
    del parts[3][12]  # the cello's change now stands one bar early
    result = joining.join([reading(p) for p in parts], NAMES)
    assert result["anchors"] == 2
    assert joined(result) == list(range(8)) + list(range(16, 24))
    (point,) = result["points"]
    assert "score bars 9-16" in point and point.split("empty bars put in: ")[1].startswith(
        "cello 1."
    )
    # after the mark the parts are in step again: the same music stands side by side
    last = result["bars"][-1]["sources"]
    assert len({b.measures[0].findtext("note/pitch/step") for b in last}) == 1


def test_a_mark_only_one_part_lacks_does_not_split_or_block():
    parts = [music() for _ in NAMES]
    for part in parts[:3]:
        part[15] = part[15].replace("</measure>", DOUBLE + "</measure>")
    result = joining.join([reading(p) for p in parts], NAMES)
    assert joined(result) == list(range(24)) and result["anchors"] == 1


def test_a_mark_that_could_be_either_of_two_is_no_anchor():
    # one part shows both repeat signs, the other only one of them: which one cannot be told
    a = [bar(k, after=REPEAT if k in (7, 15) else "") for k in range(24)]
    b = [bar(k, after=REPEAT if k == 15 else "") for k in range(24)]
    assert joining.join([reading(a), reading(b)], NAMES[:2])["anchors"] == 0


def test_a_rest_written_once_counts_as_its_bars_and_is_reported():
    opened = (
        "<measure><attributes><divisions>2</divisions><time><beats>3</beats><beat-type>4</beat-type>"
        "</time><measure-style><multiple-rest>3</multiple-rest></measure-style></attributes>"
        '<note><rest measure="yes"/><duration>6</duration></note></measure>'
    )
    rest = '<measure><note><rest measure="yes"/><duration>6</duration></note></measure>'
    once = reading([bar(0), bar(1), opened, bar(5), bar(6)])
    out = reading([bar(0), bar(1), opened, rest, rest, bar(5), bar(6)])
    assert len(once) == len(out) == 7
    # a whole bar of 3/4 at 2 divisions a quarter lasts 6
    assert [m.findtext("note/duration") for m in once[3].measures] == ["6"]
    result = joining.join([once, out], NAMES[:2])
    assert joined(result) == list(range(7))
    assert "violin 1: page 1 bar 3: a rest written once, counted as 3 bars" in result["inferred"]


def test_a_stretch_on_a_staff_that_repair_rebuilt_is_not_joined():
    # the cello part's fourteenth bar stands on a line that the repair had to put together again: however
    # well the counts agree, a bar may have been split there and another lost
    parts = [reading(music()) for _ in NAMES]
    parts[3][13].info = {"notes": ["part 1: first staff of a falsely split staff"]}
    result = joining.join(parts, NAMES)
    assert joined(result) == list(range(8))  # only the stretch that holds the bar is refused
    (point,) = result["points"]
    assert "cello: its staff or bar lines had to be rebuilt" in point
    assert "first at page 1 bar 14" in point


def test_a_repaired_note_value_alone_does_not_refuse_a_stretch():
    parts = [reading(music()) for _ in NAMES]
    parts[3][13].info = {"notes": ["part 1: value halved on event 2 (1 to 1/2)"]}
    assert joined(joining.join(parts, NAMES)) == list(range(24))


def test_every_note_that_marks_a_rebuilt_line_is_still_written_by_the_repair():
    # the join knows a rebuilt line by these words; reworded notes would switch the rule off in silence
    source = Path(repair.__file__).read_text(encoding="utf-8")
    written = source.replace(source[source.index("REBUILT = (") : source.index("STEPS = ")], "")
    assert [text for text in repair.REBUILT if text not in written] == []
