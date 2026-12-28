"""Repair changes only what it must: every other element of a bar stays, at its own time."""

from fractions import Fraction

from lxml import etree

from score_pipeline import repair

DIVISIONS = 4


def note(step, duration, kind, voice=1, extra=""):
    pitch = "<rest/>" if step == "r" else f"<pitch><step>{step}</step><octave>4</octave></pitch>"
    length = "" if duration is None else f"<duration>{duration}</duration>"
    grace = "<grace/>" if duration is None else ""
    return f"<note>{grace}{extra}{pitch}{length}<voice>{voice}</voice><type>{kind}</type></note>"


def quarters(steps, voice=1):
    return "".join(note(s, DIVISIONS, "quarter", voice) for s in steps)


WORDS = (
    '<direction placement="above"><direction-type><words>{}</words></direction-type></direction>'
)
MARK = (
    "<direction><direction-type><rehearsal>A</rehearsal></direction-type>"
    "<offset>2</offset></direction>"
)
HARMONY = (
    "<harmony><root><root-step>C</root-step></root><kind>major</kind><offset>4</offset></harmony>"
)
BASS = "<figured-bass><figure><figure-number>6</figure-number></figure><duration>4</duration></figured-bass>"
CLEF = "<attributes><clef><sign>{}</sign><line>{}</line></clef></attributes>"
START = (
    f"<attributes><divisions>{DIVISIONS}</divisions><key><fifths>0</fifths></key>"
    "<time><beats>4</beats><beat-type>4</beat-type></time>"
    "<clef><sign>G</sign><line>2</line></clef></attributes>"
)
FULL = (
    '<print new-system="yes"/>'
    + START
    + '<barline location="left"><bar-style>heavy-light</bar-style></barline>'
    + WORDS.format("Allegro")
    + HARMONY
    + note("C", None, "eighth")
    + quarters("CD")
    + CLEF.format("F", "4")
    + MARK
    + BASS
    + '<sound tempo="96"/>'
    + quarters("EF")
    + CLEF.format("C", "3")
    + "<backup><duration>16</duration></backup>"
    + note("G", 8, "half", 2)
    + "<forward><duration>4</duration></forward>"
    + WORDS.format("dolce")
    + note("A", 4, "quarter", 2)
    + WORDS.format("fine")
    + '<barline location="right"><bar-style>light-light</bar-style></barline>'
)


def score(*bars):
    body = "".join(f'<measure number="{n}">{bar}</measure>' for n, bar in enumerate(bars, 1))
    return etree.fromstring(
        f'<score-partwise><part-list><score-part id="P1"><part-name>a</part-name></score-part>'
        f'</part-list><part id="P1">{body}</part></score-partwise>'
    )


def walk(root):
    """Per bar, every element in order as (time in quarters, what it is); lengths in quarters."""
    div, bars = 1, []
    for measure in root.findall("part/measure"):
        at, seen = Fraction(0), []
        for el in measure:
            div = int(el.findtext("divisions") or div)
            copy = etree.fromstring(etree.tostring(el))
            for d in copy.iter("divisions"):
                d.getparent().remove(d)
            for d in copy.iter("duration", "offset"):
                d.text = str(Fraction(int(d.text), div))
            when = at
            if el.tag == "backup":
                at -= Fraction(int(el.findtext("duration")), div)
            elif el.tag == "forward":
                at += Fraction(int(el.findtext("duration")), div)
            elif el.tag == "note" and el.find("chord") is None:
                at += Fraction(int(el.findtext("duration") or 0), div)
            seen.append((when, etree.tostring(copy).decode().strip()))
        bars.append(seen)
    return bars


def others(bar):
    moves = ("<note", "<backup", "<forward")
    return sorted((t, x) for t, x in bar if not x.startswith(moves))


def placed(steps, lengths, voice=1):
    """Notes with the positions on the page that tell one rhythm repair from another."""
    return "".join(
        note(
            s,
            d,
            {8: "half", 6: "quarter", 4: "quarter", 2: "eighth"}[d],
            voice,
            f"<!--imgpos: {100 * n}-->",
        )
        for n, (s, d) in enumerate(zip(steps, lengths), 1)
    )


# on its own staff: a short voice beside a full one on the same staff is taken as printed
BELOW = placed("GGGG", [4, 4, 4, 4], 2).replace("</note>", "<staff>2</staff></note>")


def test_an_unchanged_bar_comes_out_element_by_element():
    plain = quarters("CDEF")
    before = walk(score(FULL, plain))
    root = score(FULL, plain)
    states = repair.repair(root)["bars"]
    assert [s["changes"] for s in states] == [[], []]  # bar 1 is doubtful for its <forward>
    assert walk(root) == before


def test_a_repaired_bar_keeps_everything_beside_its_notes():
    # the last quarter of the second bar was read with a dot it does not have
    short = (
        '<print new-system="yes"/>'
        + WORDS.format("a")
        + note("B", None, "eighth")
        + placed("CD", [4, 4])
        + CLEF.format("F", "4")
        + MARK
        + HARMONY
        + placed("CDEF", [4, 4, 4, 6]).split("</note>", 2)[2]
        + BASS
        + '<sound tempo="80"/>'
        + CLEF.format("G", "2")
        + "<backup><duration>18</duration></backup>"
        + BELOW
    )
    bars = (START + quarters("CDEF"), short, quarters("CDEF"))
    before = walk(score(*bars))
    root = score(*bars)
    states = repair.repair(root)["bars"]
    assert [s["state"] for s in states] == ["consistent", "repaired", "consistent"]
    after = walk(root)
    # what closed the bar still closes it, now that the bar is the right length
    expected = [(Fraction(4) if t == Fraction(9, 2) else t, x) for t, x in others(before[1])]
    assert others(after[1]) == sorted(expected)
    assert after[0] == before[0] and after[2] == before[2]


def test_what_cannot_keep_its_time_is_named():
    # a dot too many on the last note: the bar gets shorter than the time of the last words
    long = (
        placed("CDEF", [4, 4, 4, 6])
        + "<backup><duration>1</duration></backup>"
        + WORDS.format("late")
        + "<forward><duration>1</duration></forward>"
        + "<backup><duration>18</duration></backup>"
        + BELOW
    )
    root = score(START + quarters("CDEF"), long, quarters("CDEF"))
    states = repair.repair(root)["bars"]
    assert states[1]["state"] == "repaired"
    assert any("could not keep direction (words) at its time" in c for c in states[1]["changes"])
    assert len(root.findall("part/measure/direction")) == 1


def test_a_split_bar_keeps_words_in_the_half_they_stood_in():
    # the second part runs two bars together: it is split, and each word goes with its half
    double = quarters("CDEF") + WORDS.format("late") + quarters("GABC") + WORDS.format("end")
    root = score(START + quarters("CDEF"), quarters("CDEF"))
    other = etree.fromstring(f'<part id="P2"><measure number="1">{START + double}</measure></part>')
    root.append(other)
    root.append(etree.fromstring(etree.tostring(root[1]).replace(b"P1", b"P3")))
    repair.repair(root)
    halves = root.findall("part")[1].findall("measure")
    assert [[w.text for w in m.iter("words")] for m in halves] == [[], ["late", "end"]]
    words = [[el.tag for el in m if el.tag in ("direction", "note")] for m in halves]
    assert words[1] == ["direction", "note", "note", "note", "note", "direction"]


def test_notes_that_share_a_voice_and_sound_together_stay_together():
    # the second staff writes two lines under one voice number; the first staff needs a repair
    long = (
        placed("CDEF", [4, 4, 4, 6])
        + "<backup><duration>18</duration></backup>"
        + BELOW
        + "<backup><duration>16</duration></backup>"
        + BELOW.replace("<step>G</step>", "<step>B</step>")
    )

    def times(root):
        bar = walk(root)[1]
        return [(t, x.split("<step>")[1][0]) for t, x in bar if "<step>" in x]

    bars = (START + quarters("CDEF"), long, quarters("CDEF"))
    before = times(score(*bars))
    root = score(*bars)
    states = repair.repair(root)["bars"]
    assert states[1]["changes"]
    assert times(root) == before


def test_a_dropped_clef_of_the_second_staff_is_named():
    # the second staff is filled in one system of three: one staff read as two, so it is unfolded
    staves = START.replace("</time>", "</time><staves>2</staves>").replace(
        "</clef>", '</clef><clef number="2"><sign>F</sign><line>4</line></clef>'
    )
    system = '<print new-system="yes"/>'
    two = system + quarters("CDEF") + "<backup><duration>16</duration></backup>" + BELOW
    root = score(staves + quarters("CDEF"), two, system + quarters("CDEF"))
    states = repair.repair(root)["bars"]
    assert not root.findall(".//clef[@number='2']")
    assert any("clef of the second staff" in c for s in states for c in s["changes"])


def test_a_plain_bar_line_that_is_dropped_is_named():
    bar = repair.Bar(score(START + quarters("CD") + "").find("part/measure"), 1)
    other = repair.Bar(score(quarters("EF")).find("part/measure"), bar.div)
    bar.tail = [
        etree.fromstring('<barline location="right"><bar-style>heavy</bar-style></barline>')
    ]
    repair.join_bars(bar, other)
    assert any("could not keep bar-style" in c for c in bar.changes)


def test_a_voice_with_notes_that_sound_together_gets_no_rhythm_change():
    # the dot that makes this bar too long is left: the voice holds a second line under one number
    long = (
        placed("CDEF", [4, 4, 4, 6])
        + "<backup><duration>18</duration></backup>"
        + placed("GA", [4, 4])
    )
    bars = (START + quarters("CDEF"), long, quarters("CDEF"))
    before = walk(score(*bars))
    root = score(*bars)
    bar = repair.repair(root)["bars"][1]
    assert bar["state"] == "doubtful" and not bar["changes"]
    assert any("sound together" in d for d in bar["doubts"])
    assert walk(root)[1] == before[1]


def test_cutting_a_bar_again_keeps_together_what_sounded_together():
    two = quarters("CD") + "<backup><duration>8</duration></backup>" + quarters("GA")
    bar = repair.Bar(score(START + two).find("part/measure"), 1)
    events = next(iter(bar.voices.values()))
    for e, x in zip(events, [100, 200, 100, 200]):
        e.x = x
    cut = repair.recut([bar], [])
    assert [e.onset for e in next(iter(cut[0].voices.values()))] == [0, 1, 0, 1]
