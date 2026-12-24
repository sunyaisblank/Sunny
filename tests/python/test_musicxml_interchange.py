"""Export Scores through the stdio server and read them as another notation program would.

The last test reads the MIDI export of the same Scores with mido.

SUNNY_MUSICXML_SCHEMA names a directory holding the W3C MusicXML 4.0 schema files. Every
export must satisfy them, and music21 must read it without a warning. The expected facts
are worked out from the stored Score alone. Facts that music21 does not keep (offsets of
spans, chord-note ownership, lyric extensions) are read from the XML tree by the cursor
rules of the MusicXML 4.0 reference.
"""

from __future__ import annotations

import base64
import hashlib
import io
import os
import warnings
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict
from fractions import Fraction
from pathlib import Path

import mido
import pytest
from test_lilypond_engraving import (
    APPOGGIATURA,
    ARPEGGIO,
    BASS,
    CLARINET,
    D_MAJOR,
    DYNAMICS,
    GLISSANDO_END,
    GLISSANDO_START,
    PIANO,
    SNARE_DRUM,
    TREBLE,
    VIOLIN,
    Expected,
    ScoreExporter,
    _direction,
    _fraction,
    _grace,
    _group,
    _key,
    _metre,
    _note,
    _ornament,
    _part,
    _rest,
    _technical,
    _time,
    _tuplet,
    _voice,
    end_marks_score,
    grace_score,
    lines_score,
    local_metres_score,
    lyrics_score,
    marks_score,
    staves_score,
)
from test_mcp_workspace_workflow import _call

# https://github.com/w3c/musicxml at 799e2defb2ece0ae7bafe08dcbcac25b2c631d53 (v4.0), schema/.
SCHEMA_FILES = {
    "musicxml.xsd": "bfe37ed25a9ec00e6f2591d53df260b84efe12aed209ba3ac0a76f9287665a99",
    "xlink.xsd": "6e601f8eeb41618b50e4c7f944dff754e57ea43b602755470dda24c9c2f6df92",
    "xml.xsd": "616a3077df5cfc954ac74a75abe9697b95eef7a85dbe09367d995a483e840eb5",
}

DOUBLE_BASS, PICCOLO, ALTO_SAX, HORN = 3, 10, 22, 25
# Any instrument may play any MIDI key.
EVERY_KEY = {
    f"{kind}_{end}": {"letter": letter, "accidental": 0, "octave": octave}
    for kind in ("absolute", "comfortable")
    for end, letter, octave in (("low", 0, -1), ("high", 4, 9))
}
QUARTER, EIGHTH, HALF, SIXTEENTH = Fraction(1, 4), Fraction(1, 8), Fraction(1, 2), Fraction(1, 16)

# ArticulationType, in order: the <notations> path MusicXML gives it.
ARTICULATIONS = (
    "articulations/staccato",
    "articulations/staccatissimo",
    "articulations/tenuto",
    "articulations/detached-legato",
    "articulations/accent",
    "articulations/strong-accent",
    "dynamics/sfz",
    "dynamics/fp",
    "fermata",
    "ornaments/trill-mark",
    "ornaments/mordent",
    "ornaments/inverted-mordent",
    "ornaments/turn",
    "ornaments/inverted-turn",
    "ornaments/tremolo type=unmeasured 0",
    "technical/harmonic",
    "glissando",
    "glissando",
    "technical/snap-pizzicato",
    "technical/down-bow",
    "technical/up-bow",
    "technical/open-string",
    "technical/stopped",
    "technical/other-technical muted",
    "technical/other-technical bend-up",
    "technical/other-technical bend-down",
)
ORNAMENTS = (*ARTICULATIONS[9:14], "ornaments/shake")
TRILL_STEPS = ("unison", "half", "whole")
NOTE_HEADS = "normal diamond x slash triangle circle-x square normal".split()
# What music21 calls each mark it keeps.
MUSIC21_MARKS = {
    "articulations/staccato": "Staccato",
    "articulations/staccatissimo": "Staccatissimo",
    "articulations/tenuto": "Tenuto",
    "articulations/detached-legato": "DetachedLegato",
    "articulations/accent": "Accent",
    "articulations/strong-accent": "StrongAccent",
    "articulations/breath-mark": "BreathMark",
    "articulations/caesura": "Caesura",
    "fermata": "Fermata",
    "arpeggiate": "ArpeggioMark",
    "ornaments/trill-mark": "Trill",
    "ornaments/mordent": "Mordent",
    "ornaments/inverted-mordent": "InvertedMordent",
    "ornaments/turn": "Turn",
    "ornaments/inverted-turn": "InvertedTurn",
    "ornaments/shake": "Shake",
    "ornaments/tremolo": "Tremolo",
    "technical/harmonic": "StringHarmonic",
    "technical/snap-pizzicato": "SnapPizzicato",
    "technical/down-bow": "DownBow",
    "technical/up-bow": "UpBow",
    "technical/open-string": "OpenString",
    "technical/stopped": "Stopped",
    "technical/fingering": "Fingering",
    "technical/string": "StringIndication",
    "technical/bend": "FretBend",
    "technical/other-technical": "TechnicalIndication",
}
BEAT_UNITS = "whole half half. quarter quarter. eighth eighth. 16th".split()


# --- Reading -------------------------------------------------------------------


@pytest.fixture(scope="session")
def schema():
    """Load the official schema from the configured directory, or skip."""
    configured = os.environ.get("SUNNY_MUSICXML_SCHEMA")
    if not configured:
        pytest.skip("SUNNY_MUSICXML_SCHEMA selects the W3C MusicXML 4.0 schema files")
    import xmlschema

    paths = {name: Path(configured) / name for name in SCHEMA_FILES}
    for name, digest in SCHEMA_FILES.items():
        assert hashlib.sha256(paths[name].read_bytes()).hexdigest() == digest, name
    return xmlschema.XMLSchema(
        str(paths["musicxml.xsd"]),
        locations={
            "http://www.w3.org/XML/1998/namespace": str(paths["xml.xsd"]),
            "http://www.w3.org/1999/xlink": str(paths["xlink.xsd"]),
        },
        allow="local",
    )


class Reader(ScoreExporter):
    """Validate each export and read it with music21 and by its own XML tree."""

    def __init__(self, schema, directory, monkeypatch):
        """Keep one workspace and the schema."""
        super().__init__(directory, monkeypatch)
        self.schema = schema

    def read(self, parts, **changes):
        """Return the stored Score's facts and those of its export."""
        score, exported = self.export("score_compile_to_musicxml", parts, **changes)
        errors = [
            f"{error.path}: {error.reason}"
            for error in self.schema.iter_errors(exported["xml"].encode())
        ]
        assert errors == []
        messages = [row["message"] for row in exported["report"]["diagnostics"]]
        return Expected(score), Read(exported["xml"], messages)


@pytest.fixture
def reader(schema, tmp_path, monkeypatch):
    """Read exports against the configured schema."""
    return Reader(schema, tmp_path, monkeypatch)


def _whole(quarters):
    """Return a music21 time in whole notes; it rounds denominators above 65535."""
    return Fraction(quarters).limit_denominator(65535) / 4


def _name(pitch):
    """Name a music21 pitch as Expected does."""
    accidental = int(pitch.accidental.alter) if pitch.accidental else 0
    return f"{'CDEFGAB'.index(pitch.step)}:{accidental}:{pitch.octave}"


class Read:
    """One export as music21 and as its XML tree report it, in whole notes."""

    def __init__(self, xml, messages):
        """Parse the document twice."""
        from music21 import converter

        self.messages = messages
        with warnings.catch_warnings():
            warnings.simplefilter("error")
            self.score = converter.parseData(xml, format="musicxml")
        self.staves = list(self.score.parts)
        self.root = ET.fromstring(xml)
        self.notes, self.points, self.bar_starts = [], [], []
        for part in self.root.findall("part"):
            starts = self._walk(part, len(self.bar_starts))
            self.bar_starts += [starts] * int(part.findtext(".//staves", "1"))

    def _walk(self, part, first_staff):
        """Follow the cursor of one Part; return the times of its barlines."""
        starts, divisions = [Fraction(0)], 0
        for measure in part:
            start = starts[-1]
            cursor = reached = onset = Fraction(0)
            for node in measure:
                divisions = int(node.findtext("divisions", str(divisions)))
                units = Fraction(node.findtext("duration", "0")) / 4 / (divisions or 1)
                staff = first_staff + int(node.findtext("staff", "1")) - 1
                if node.tag == "note":
                    if node.find("chord") is None:
                        onset, cursor = cursor, cursor + units
                    self.notes.append(
                        {
                            "staff": staff,
                            "voice": int(node.findtext("voice")) - 1,
                            "time": start + onset,
                            "length": units,
                            "node": node,
                        }
                    )
                elif node.tag in ("backup", "forward"):
                    cursor += units if node.tag == "forward" else -units
                    assert cursor >= 0
                else:
                    offset = Fraction(node.findtext("offset", "0")) / 4 / (divisions or 1)
                    self.points.append((staff, start + cursor + offset, node))
                reached = max(reached, cursor)
            starts.append(start + reached)
        return starts

    def directions(self, name):
        """Return the staff, time and element of each direction of one type."""
        return [
            (staff, time, child)
            for staff, time, node in self.points
            if node.tag == "direction"
            for child in node.findall(f"direction-type/{name}")
        ]

    def time(self, staff, item):
        """Return a music21 item's time. music21 shortens a bar that ends in a <forward>."""
        bar = item.getContextByClass("Measure")
        return self.bar_starts[staff][bar.number - 1] + _whole(item.getOffsetInHierarchy(bar))

    def columns(self, score=None):
        """Yield each music21 note, chord or unpitched note with its staff and time."""
        for staff, stream in enumerate((score or self.score).parts):
            for item in stream.recurse().notes:
                if "ChordSymbol" not in item.classes:
                    yield staff, self.time(staff, item), item

    @staticmethod
    def members(item):
        """Return (pitch, note) for a note, an unpitched note or each note of a chord."""
        if "Unpitched" in item.classes:
            return [(_name(item.displayPitch()), item)]
        notes = item.notes if item.isChord else [item]
        return [(_name(note.pitch), note) for note in notes]

    def heads(self, score=None):
        """Return (staff, time, pitch) -> (length, tie type) for each main-time head."""
        result = {}
        for staff, time, item in self.columns(score):
            if item.duration.isGrace:
                continue
            for pitch, note in self.members(item):
                assert (staff, time, pitch) not in result
                tie = note.tie.type if note.tie else None
                result[staff, time, pitch] = (_whole(item.quarterLength), tie)
        return result

    def sounds(self, score=None):
        """Join tied heads into sounding notes, on whichever staff each continues."""
        heads = self.heads(score)
        parts = self._part_of_staff()
        starts = defaultdict(list)
        for (staff, time, pitch), (_, tie) in heads.items():
            if tie in ("stop", "continue"):
                starts[parts[staff], time, pitch].append(staff)
        result = []
        for (staff, start, pitch), (length, tie) in heads.items():
            if tie in ("stop", "continue"):
                continue
            here, time, total = staff, start, length
            while tie in ("start", "continue"):
                time += heads[here, time, pitch][0]
                (here,) = starts[parts[staff], time, pitch]
                length, tie = heads[here, time, pitch]
                total += length
            result.append((staff, start, pitch, total))
        return sorted(result)

    def _part_of_staff(self):
        """Return the Part index of each staff."""
        return [
            index
            for index, part in enumerate(self.root.findall("part"))
            for _ in range(int(part.findtext(".//staves", "1")))
        ]

    def pairs(self, name):
        """Join the starts and stops of one <notations> span by number in document order."""
        marks = [(note, note["node"].findall(f"notations/{name}")) for note in self.notes]
        return _paired((note, mark) for note, found in marks for mark in found)

    def music21_spans(self, name):
        """Return the staff and both times of each music21 spanner."""
        places = {item.id: (staff, time) for staff, time, item in self.columns()}
        return sorted(
            (*places[spanner.getFirst().id], places[spanner.getLast().id][1])
            for spanner in self.score.recurse().getElementsByClass(name)
        )

    def state(self, name, describe):
        """Return each staff's state objects of one class as (staff, time, description)."""
        return sorted(
            (staff, self.time(staff, item), describe(item))
            for staff, stream in enumerate(self.staves)
            for item in stream.recurse().getElementsByClass(name)
            if item.classes[0] != "Barline" or item.type != "regular"
        )


def _paired(marks):
    """Pair (owner, element) marks: a stop ends the open span with its number."""
    result, opened = [], {}
    for owner, mark in marks:
        number = mark.get("number", "1")
        if mark.get("type") == "stop":
            result.append((*opened.pop(number), owner, mark))
        else:
            assert number not in opened, "two open spans share a number"
            opened[number] = (owner, mark)
    assert not opened
    return result


# --- Notes, for every Score --------------------------------------------------------


def _stored(expected, note):
    """Return the one stored event whose span holds a written note or rest."""
    (event,) = (
        event
        for event in expected.events
        if "duration" in event
        and (event["staff"], event["voice"]) == (note["staff"], note["voice"])
        and event["time"] <= note["time"] < event["time"] + _fraction(event["duration"])
    )
    return event


def _written_pitch(node):
    """Name the staff position of a <note>."""
    if (pitch := node.find("pitch")) is not None:
        alter = int(pitch.findtext("alter", "0"))
        step, octave = pitch.findtext("step"), pitch.findtext("octave")
    else:
        alter = 0
        step, octave = (node.findtext(f"unpitched/display-{field}") for field in ("step", "octave"))
    return f"{'CDEFGAB'.index(step)}:{alter}:{octave}"


def _check_notes(expected, read):
    """Compare every pitch, onset, length, tie, grace, line, tuplet, beam, rest and bar."""
    from music21 import duration

    assert read.sounds() == expected.sounds()
    concert = Expected(expected.score)
    for event in concert.events:
        event["shift"] = 0
    assert read.sounds(read.score.toSoundingPitch()) == concert.sounds()
    graces = sorted(
        (
            staff,
            time,
            pitch,
            _whole(duration.convertTypeToQuarterLength(item.duration.type, item.duration.dots)),
            item.duration.slash,
        )
        for staff, time, item in read.columns()
        if item.duration.isGrace
        for pitch, _ in read.members(item)
    )
    assert graces == sorted(
        (staff, time, *details) for staff, (time, _), *details in expected.graces()
    )
    _check_lines(expected, read)
    _check_rhythm(expected, read)


def _check_lines(expected, read):
    """Compare slurs and glissandi; each leaves and reaches the right tied head."""
    slurs, glissandi = [], []
    for name, rows in (("slur", slurs), ("glissando", glissandi)):
        times = []
        for first, _, last, _ in read.pairs(name):
            start, end = _stored(expected, first), _stored(expected, last)
            pitches = (
                (expected.pitches(start), expected.pitches(end))
                if name == "slur"
                else (_written_pitch(first["node"]), _written_pitch(last["node"]))
            )
            ends = expected.moment(start), expected.moment(end)
            rows.append((start["staff"], *ends, " ".join(pitches)))
            times.append((first["staff"], first["time"], last["time"]))
            at_onset, at_release = (first, last) if name == "slur" else (last, first)
            owner = _stored(expected, at_onset)
            assert at_onset["time"] == owner["time"]
            if not expected.is_grace(owner := _stored(expected, at_release)):
                release = owner["time"] + _fraction(owner["duration"])
                assert at_release["time"] + at_release["length"] == release
        assert read.music21_spans(name.capitalize()) == sorted(times)
    assert sorted(slurs) == expected.slurs()
    assert sorted(glissandi) == expected.glissandi()


def _tuplets(read):
    """Return the staff, first and last onset and ratio of each music21 tuplet."""
    result, opened = [], []
    for staff, stream in enumerate(read.staves):
        for item in stream.recurse().notesAndRests:
            time = read.time(staff, item)
            for tuplet in item.duration.tuplets:
                if tuplet.type in ("start", "startStop"):
                    ratio = f"{tuplet.numberNotesActual}/{tuplet.numberNotesNormal}"
                    opened.append((staff, time, ratio))
            for tuplet in reversed(item.duration.tuplets):
                if tuplet.type in ("stop", "startStop"):
                    _, start, ratio = opened.pop()
                    result.append((staff, start, time, ratio))
    assert not opened
    return sorted(result)


def _beams(expected):
    """Return the primary beam state of each stored member."""
    members = {}
    for part in expected.score["parts"]:
        for measure in part["measures"]:
            for voice in measure["voices"]:
                for group in voice.get("beam_groups", ()):
                    first, *middle, last = group["event_ids"]
                    members.update({first: "begin", last: "end"})
                    members.update(dict.fromkeys(middle, "continue"))
    return {
        (event["staff"], event["voice"], event["time"], event["type"]): members[event["id"]]
        for event in expected.events
        if event["id"] in members
    }


def _check_rhythm(expected, read):
    """Compare voices, tuplets, beams, rests, note values and measure starts."""
    stored = {
        event["id"]: event for event in expected.events if event["type"] in ("note_group", "rest")
    }
    lengths, rests = defaultdict(Fraction), {}
    for note in read.notes:
        node, event = note["node"], _stored(expected, note)
        assert (node.find("rest") is not None) == (event["type"] == "rest")
        if node.find("chord") is None:
            lengths[event["id"]] += note["length"]
        if event["type"] == "rest":
            rests[event["id"]] = node.get("print-object") != "no"
        # The written value, dots and ratio multiply out to the exact <duration>.
        if node.find("type") is not None and node.find("grace") is None:
            name = node.findtext("type").replace("eighth", "8").replace("quarter", "4")
            digits = "".join(filter(str.isdigit, name))
            value = {"breve": Fraction(2), "whole": Fraction(1), "half": HALF}.get(name)
            value = value or Fraction(1, int(digits))
            value *= 2 - Fraction(1, 2 ** len(node.findall("dot")))
            value *= Fraction(node.findtext("time-modification/normal-notes", "1"))
            value /= Fraction(node.findtext("time-modification/actual-notes", "1"))
            assert value == note["length"]
        # A single tuplet states its own counts: 6:4 is not 3:2.
        tuplet = event.get("tuplet_context")
        if tuplet and not tuplet.get("nested_in"):
            counts = [node.findtext(f"time-modification/{c}-notes") for c in ("actual", "normal")]
            assert counts == [str(tuplet["actual"]), str(tuplet["normal"])]
    assert lengths == {
        identity: Fraction(0) if "notes" in event and expected.is_grace(event) else length
        for identity, event in stored.items()
        for length in [_fraction(event["duration"])]
    }
    assert rests == {i: event["visible"] for i, event in stored.items() if event["type"] == "rest"}

    assert _tuplets(read) == expected.tuplets()
    beams = {
        (note["staff"], note["voice"], note["time"], _stored(expected, note)["type"]): beam.text
        for note in read.notes
        for beam in note["node"].findall("beam[@number='1']")
    }
    assert beams == _beams(expected)
    names = {"start": "begin", "continue": "continue", "stop": "end"}
    assert Counter(
        (staff, time, names[item.beams.getTypeByNumber(1)])
        for staff, time, item in read.columns()
        if item.beams.beamsList
    ) == Counter(
        (staff, time, state) for (staff, _, time, kind), state in beams.items() if kind != "rest"
    )
    assert read.bar_starts == expected.bar_starts


def crossing_score():
    """Return spans of several Voices and staves that are open together, on split notes."""
    split = Fraction(5, 8)
    piano = _part(
        "Piano",
        PIANO,
        [
            _voice(
                _group(HALF, _note("G4", articulation=GLISSANDO_START), slur_start=True),
                _direction("ottava_start", ottava_shift=12),
                _group(HALF, "A4"),
            ),
            _voice(  # Opens while the first Voice's slur and glissando are open.
                _group(HALF, "C4"),
                _group(HALF, _note("D4", articulation=GLISSANDO_START), slur_start=True),
                index=1,
            ),
            _voice(
                _group(HALF, "C3", slur_start=True),
                _direction("ottava_start", ottava_shift=-24),
                _group(HALF, "D3"),
                index=2,
                staff=1,
            ),
        ],
        [
            _voice(  # A slur and a glissando end where others begin, on tied heads.
                _group(
                    split,
                    _note("C5", articulation=GLISSANDO_END),
                    _note("G5", articulation=GLISSANDO_START),
                    slur_end=True,
                    slur_start=True,
                ),
                _group(Fraction(3, 8), _note("E5", articulation=GLISSANDO_END), slur_end=True),
            ),
            _voice(
                _group(HALF, _note("F4", articulation=GLISSANDO_END), slur_end=True),
                _group(HALF, "E4"),
                index=1,
            ),
            _voice(
                _group(HALF, "E3", slur_end=True),
                _direction("ottava_end"),
                _group(HALF, "F3"),
                index=2,
                staff=1,
            ),
        ],
        [
            _voice(  # These stops precede their starts in the document.
                _group(HALF, "C5"),
                _direction("ottava_end"),
                _direction("pedal_up"),
                _group(HALF, "D5"),
            ),
            _voice(_group(1, "A4"), index=1),
            _voice(_direction("pedal_down"), _group(1, "C3"), index=2, staff=1),
        ],
        definition={"staff_count": 2, "staff_clefs": [TREBLE, BASS]},
    )
    return [piano], {}


def rhythm_score():
    """Return a sextuplet, beams that hold a rest, hidden rests and bars of rest."""
    sextuplet = _tuplet(1, 6, 4, SIXTEENTH)
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(
            *(_group(Fraction(1, 24), name, **sextuplet) for name in ("C5", "D5", "E5")),
            _rest(Fraction(1, 24), **sextuplet),
            *(_group(Fraction(1, 24), name, **sextuplet) for name in ("F5", "G5")),
            _group(HALF, "A5"),
            beams=[range(6)],
        ),
        _voice(_rest(Fraction(3, 4))),
        _voice(_rest(QUARTER, visible=False), _group(EIGHTH, "C5"), _rest(Fraction(3, 8))),
    )
    return [violin], {"time_map": [_metre(1, [1] * 3, 4)]}


SCORES = (
    grace_score,
    lines_score,
    marks_score,
    staves_score,
    local_metres_score,
    lyrics_score,
    crossing_score,
    rhythm_score,
)


@pytest.mark.parametrize("build", SCORES, ids=lambda build: build.__name__)
def test_every_score_is_valid_and_keeps_its_notes(reader, build):
    """The schema admits the export; both readings hold the stored notes, lines and rhythm."""
    parts, changes = build()
    expected, read = reader.read(parts, **changes)
    _check_notes(expected, read)


# --- Marks ---------------------------------------------------------------------


def _expected_marks(note):
    """Return the MusicXML form of everything stored on one Note."""
    marks = []
    ornament = note.get("ornament")
    if "articulation" in note:
        marks.append(ARTICULATIONS[note["articulation"]])
    if ornament and ornament["type"] == ARPEGGIO:
        way = ("arpeggiate direction=up", "arpeggiate direction=down", "arpeggiate")
        marks.append(way[ornament["arpeggio_direction"]])
    elif ornament:
        mark = ORNAMENTS[ornament["type"]]
        step = f" trill-step={TRILL_STEPS[ornament['trill_interval']]}"
        marks.append(mark + step if ornament["type"] == 0 else mark)
    for technical in note.get("technical", ()):
        number = technical.get("number")
        texts = {
            2: f"position {number}",
            3: f"bowing pattern: {technical.get('pattern')}",
            5: "slide "
            + ("into", "out-of", "ascending", "descending")[technical["slide_direction"]],
            6: "hammer-on",
            7: "pull-off",
            9: "vibrato " + ("slow", "normal", "fast", "none")[technical["vibrato_speed"]],
        }
        kind = technical["type"]
        if kind == 0:
            marks += [f"technical/fingering {finger}" for finger in technical["fingering"]]
        elif kind == 1:
            marks.append(f"technical/string {number}")
        elif kind == 4:
            marks.append("articulations/breath-mark")
        elif kind == 8:
            marks.append(f"technical/bend {Fraction(technical['bend_cents'], 100)}")
        elif kind == 10:
            marks.append("articulations/caesura")
        else:
            marks.append(f"technical/other-technical {texts[kind]}")
    return sorted(marks)


def _found_marks(node):
    """Describe the marks under one <note> in the same words."""
    marks = []
    for group in node.iterfind("notations/*"):
        if group.tag in ("tied", "slur", "tuplet"):
            continue
        for mark in group if len(group) else [group]:
            path = mark.tag if mark is group else f"{group.tag}/{mark.tag}"
            attributes = [f"{name}={value}" for name, value in mark.items()]
            text = (mark.text or "").strip()
            if mark.tag == "bend":
                text = str(Fraction(mark.findtext("bend-alter")))
            marks.append(" ".join(filter(None, [path, *attributes, text])))
    return sorted(marks)


def test_every_note_mark_reaches_its_note(reader):
    """Articulations, ornaments, technical marks, heads and dynamics keep their stored owner."""
    parts, changes = marks_score()
    expected, read = reader.read(parts, **changes)
    notes = iter(read.notes)
    for event in expected.events:
        if event["type"] == "rest":
            next(notes)
            continue
        for note in event["notes"]:
            node = next(notes)["node"]
            assert _found_marks(node) == _expected_marks(note)
            head = note.get("notation_head", 0)
            assert node.findtext("notehead", "normal") == NOTE_HEADS[head]
            assert (node.find("type").get("size") == "cue") == (head == 7)
    assert next(notes, None) is None

    # music21 keeps every mark of a column but the sforzandi in <notations>.
    columns = {(staff, time): item for staff, time, item in read.columns()}
    dynamics = []
    for event in expected.groups():
        item = columns[event["staff"], event["time"]]
        marks = [mark for note in event["notes"] for mark in _expected_marks(note)]
        names = {MUSIC21_MARKS[mark.split()[0]] for mark in marks if "dynamics/" not in mark}
        assert {mark.classes[0] for mark in item.articulations + item.expressions} == names
        levels = dict.fromkeys(note["dynamic"] for note in event["notes"] if "dynamic" in note)
        dynamics += [(event["staff"], event["time"], DYNAMICS[level]) for level in levels]
        heads = [note.notehead for _, note in read.members(item)]
        assert heads == [NOTE_HEADS[note.get("notation_head", 0)] for note in event["notes"]]
    assert read.state("Dynamic", lambda item: item.value) == sorted(dynamics)
    extensions = sum(1 for _ in read.root.iter("other-technical"))
    assert extensions and len(read.messages) == extensions
    assert all("<other-technical>" in message for message in read.messages)


def test_marks_that_end_a_note_stand_on_its_last_tied_head(reader):
    """A breath and a caesura follow the whole note; other marks stand on its attack."""
    marks = [_technical(4), _technical(0, fingering=[2])]
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(_group(Fraction(5, 8), _note("C5", articulation=4, technical=marks)), _rest(EIGHTH)),
        _voice(_group(Fraction(5, 8), _note("C5", technical=[_technical(10)])), _rest(EIGHTH)),
    )
    _, read = reader.read([violin], time_map=[_metre(1, [1] * 3, 4)])
    assert [_found_marks(note["node"]) for note in read.notes if note["node"].find("rest") is None]
    assert [(note["time"], _found_marks(note["node"])) for note in read.notes][:5] == [
        (Fraction(0), ["articulations/accent", "technical/fingering 2"]),
        (HALF, ["articulations/breath-mark"]),
        (Fraction(5, 8), []),
        (Fraction(3, 4), []),
        (Fraction(5, 4), ["articulations/caesura"]),
    ]


# --- Staff state, Score marks and spans ----------------------------------------------


def test_staff_state_and_score_marks_keep_their_times(reader):
    """Clefs, keys, metres, tempos, texts and signs reach every staff at their exact time."""
    parts, changes = staves_score()
    expected, read = reader.read(parts, **changes)
    bars = expected.bar_starts[0]
    middle = bars[3] + HALF
    assert read.state("Clef", lambda clef: f"{clef.sign}{clef.line or ''}") == [
        (0, bars[0], "G2"),
        (0, HALF, "C4"),
        (1, bars[0], "F4"),
        (1, HALF, "G2"),
        (1, bars[2], "C3"),
        (2, bars[0], "G2"),
        (3, bars[0], "percussion"),
        (3, bars[4], "TAB5"),
    ]
    keys = [
        (bars[0], -2, "major"),
        (bars[1], 0, "dorian"),
        (bars[2], 1, None),
        (middle, 2, "major"),
    ]
    assert read.state("KeySignature", lambda key: (key.sharps, getattr(key, "mode", None))) == [
        (staff, time, (fifths + (2 if staff == 2 else 0), mode))
        for staff in range(4)
        for time, fifths, mode in keys
    ]
    assert read.state("TimeSignature", lambda metre: metre.ratioString) == [
        (staff, bars[bar], metre)
        for staff in range(4)
        for bar, metre in enumerate(("4/4", "3/4", "3/8+2/8", "4/4"))
    ]
    # Beat unit in quarters, stated rate and the quarter rate a player follows.
    tempos = [
        (bars[0], (1.0, 120, 120.0)),
        (bars[1], (1.5, 92.5, 138.75)),
        (bars[3], (1.0, 60, 60.0)),
        (middle, (1.0, 120, 120.0)),
    ]
    assert read.state(
        "MetronomeMark",
        lambda mark: (mark.referent.quarterLength, mark.number, mark.getQuarterBPM()),
    ) == [(staff, *tempo) for staff in range(4) for tempo in tempos]
    assert read.state(
        "MetricModulation",
        lambda mark: (mark.oldReferent.quarterLength, mark.newReferent.quarterLength),
    ) == [(staff, middle, (0.5, 1.0)) for staff in range(4)]
    sounds = [
        (time, float(node.find("sound").get("tempo")))
        for staff, time, node in read.points
        if node.tag == "direction" and node.find("sound") is not None and staff == 0
    ]
    assert sounds == [(time, quarter) for time, (_, _, quarter) in tempos]
    assert read.state("RehearsalMark", lambda mark: mark.content) == [
        (staff, bars[1], "A") for staff in range(4)
    ]
    linear = "linear tempo transition"
    assert sorted((s, t, node.text) for s, t, node in read.directions("words")) == sorted(
        [
            (0, bars[0], "Allegro"),
            (2, bars[0], "Allegro"),
            *((staff, bars[1], linear) for staff in (0, 2, 3)),
            (0, bars[1], "divisi a 2"),
            (0, bars[2], "end divisi a 2"),
            (2, middle, "dolce"),
            (0, bars[4], "una corda"),
            (0, bars[4], 'say "\\\\hush"'),
            (0, bars[5], "end una corda"),
        ]
    )
    assert read.state("Segno", str) == [(0, bars[3], "<music21.repeat.Segno 'Segno'>")]
    assert read.state("Coda", str) == [(0, bars[4], "<music21.repeat.Coda 'Coda'>")]
    free = [(staff, time, node.text) for staff, time, node in read.directions("other-direction")]
    assert free == [(0, middle, "breath-mark"), (0, bars[4], "caesura")]
    reasons = ("point-valued", *["anonymous Sunny scale"] * 3, "breath mark", "caesura")
    assert len(read.messages) == len(reasons)
    assert all(any(reason in message for message in read.messages) for reason in reasons)


def test_octave_shifts_and_pedals_keep_both_ends(reader):
    """Each octave-shift and pedal joins its stored ends, whichever Voices hold them."""
    parts, changes = staves_score()
    expected, read = reader.read(parts, **changes)
    bars = expected.bar_starts[0]
    assert _point_spans(read, "octave-shift") == [
        (0, HALF, bars[3], "down 8", "stop 8"),
        (1, bars[2], bars[2] + Fraction(3, 8), "up 15", "stop 15"),
    ]
    assert _point_spans(read, "pedal") == [(1, bars[0], bars[3], "start", "stop")]
    # music21 keeps the staff and the start of an octave-shift, but not its end.
    starts = [(staff, start) for staff, start, _ in read.music21_spans("Ottava")]
    assert starts == [(0, HALF), (1, bars[2])]


def test_spans_whose_ends_lie_in_other_voices(reader):
    """A stop that a lower-numbered Voice stores still follows its start in the document."""
    parts, changes = crossing_score()
    _, read = reader.read(parts, **changes)
    half = Fraction(5, 2)
    assert _point_spans(read, "octave-shift") == [
        (0, HALF, half, "down 8", "stop 8"),
        (1, HALF, Fraction(3, 2), "up 15", "stop 15"),
    ]
    assert _point_spans(read, "pedal") == [(1, Fraction(2), half, "start", "stop")]


def _point_spans(read, name):
    """Return the staff, both times and the types and sizes of each direction span."""
    points = [((staff, time), node) for staff, time, node in read.directions(name)]
    result = []
    for (staff, start), first, (last_staff, end), last in _paired(points):
        assert staff == last_staff
        described = [f"{node.get('type')} {node.get('size', '')}".strip() for node in (first, last)]
        result.append((staff, start, end, *described))
    return sorted(result)


def test_hairpins_and_dynamics_state_each_level_once(reader):
    """Wedges keep both ends; a target the note already states is not printed again."""
    parts, changes = lines_score()
    _, read = reader.read(parts, **changes)
    assert _point_spans(read, "wedge") == [
        (0, HALF, 2 + HALF, "crescendo", "stop"),
        (0, Fraction(4), Fraction(5), "diminuendo", "stop"),
        (0, Fraction(5), 5 + HALF, "crescendo", "stop"),
        (0, Fraction(9), Fraction(10), "diminuendo", "stop"),
    ]
    levels = [(staff, time, node[0].tag) for staff, time, node in read.directions("dynamics")]
    assert sorted(levels) == [
        (0, 2 + HALF, "f"),
        (0, Fraction(5), "p"),
        (0, 5 + HALF, "ff"),
        (0, 5 + HALF, "mf"),
    ]
    assert len(read.messages) == 2 and all("written note value" in row for row in read.messages)


def test_barlines_and_repeats_stand_between_the_right_bars(reader):
    """What ends a bar is its right barline, what opens one is left, and each is drawn once."""
    names = ("double_bar", "repeat_start", "repeat_end", "final_bar")
    double, start, end, final = map(_direction, names)
    first = [
        _voice(start, _group(1, "C5")),
        _voice(end, start, _group(1, "D5")),
        _voice(end, _group(HALF, "E5"), double, _group(HALF, "F5")),
        _voice(double, _group(HALF, "G5"), end, start, _group(HALF, "A5")),
        _voice(final, _group(1, "B5")),
    ]
    second = _voice(final, _group(1, "B4"), index=1)  # Both Voices state this barline.
    _, read = reader.read([_part("Violin", VIOLIN, *first[:4], [first[4], second])])
    found = [
        (time, node.get("location"), node.findtext("bar-style"), node.find("repeat"))
        for _, time, node in read.points
        if node.tag == "barline"
    ]
    assert [
        (time, place, style, None if repeat is None else repeat.get("direction"))
        for time, place, style, repeat in found
    ] == [
        (0, "left", "heavy-light", "forward"),
        (1, "right", "light-heavy", "backward"),
        (1, "left", "heavy-light", "forward"),
        (2, "right", "light-heavy", "backward"),
        (2 + HALF, "middle", "light-light", None),
        (3, "right", "light-light", None),
        (3 + HALF, "middle", "light-heavy", "backward"),
        (3 + HALF, "middle", "heavy-light", "forward"),
        (4, "right", "light-heavy", None),
    ]
    for measure in read.root.iter("measure"):  # The reference orders the edges of a bar.
        places = [node.get("location") for node in measure]
        assert "left" not in places[1:] and "right" not in places[:-1]
    repeats = [
        (measure.number, side, barline.direction)
        for measure in read.staves[0].getElementsByClass("Measure")
        for side, barline in (("left", measure.leftBarline), ("right", measure.rightBarline))
        if barline is not None and "Repeat" in barline.classes
    ]
    assert repeats == [(1, "left", "start"), (1, "right", "end"), (2, "left", "start")] + [
        (2, "right", "end")
    ]


@pytest.mark.parametrize(
    ("barline", "style", "repeat", "music21_type"),
    [
        ("final_bar", "light-heavy", None, "final"),
        ("repeat_end", "light-heavy", "backward", "final"),
        ("double_bar", "light-light", None, "double"),
    ],
)
def test_marks_at_the_score_end_close_the_last_measure(
    reader, barline, style, repeat, music21_type
):
    """The last measure ends with its barline, and spans stop at its end."""
    parts, changes = end_marks_score(barline)
    expected, read = reader.read(parts, **changes)
    _check_notes(expected, read)
    end = Fraction(7, 4)
    measures = read.root.find("part").findall("measure")
    assert len(measures) == 2
    last = measures[-1][-1]
    assert (last.tag, last.get("location"), last.findtext("bar-style")) == (
        "barline",
        "right",
        style,
    )
    sign = last.find("repeat")
    assert (None if sign is None else sign.get("direction")) == repeat
    assert [time for _, time, node in read.points if node.tag == "barline"] == [end]
    assert _point_spans(read, "octave-shift") == [(0, Fraction(1), end, "down 8", "stop 8")]
    assert _point_spans(read, "pedal") == [(1, HALF, end, "start", "stop")]
    assert read.messages == []
    right = read.staves[0].getElementsByClass("Measure").last().rightBarline
    assert (right.type, getattr(right, "direction", None)) == (
        music21_type,
        "end" if repeat else None,
    )


def test_measure_local_metres_and_keys_keep_their_own_part(reader):
    """Each Part states the metre and key of its own bars."""
    parts, changes = local_metres_score()
    _, read = reader.read(parts, **changes)
    assert read.state("TimeSignature", lambda metre: metre.ratioString) == [
        (0, 0, "3/4"),
        (1, 0, "2/4"),
    ]
    assert read.state("KeySignature", lambda key: key.sharps) == [
        (0, 0, 0),
        (1, 0, 0),
        (1, HALF, 2),
    ]


# --- Words, names and harmony ----------------------------------------------------------


def test_lyrics_keep_every_verse_word_and_extension(reader):
    """Each verse keeps its syllables, word positions and melismas on their notes."""
    parts, changes = lyrics_score()
    expected, read = reader.read(parts, **changes)
    names = ("single", "begin", "middle", "end")
    stored = [
        (event["time"], lyric["verse"], names[lyric["syllabic"]], lyric["text"])
        for event in expected.groups()
        for lyric in event["notes"][0].get("lyrics", ())
    ]
    # An extension runs to the last note before the next syllable of its verse.
    onsets = [event["time"] for event in expected.groups() if not expected.is_grace(event)]
    extends = []
    for event in expected.groups():
        for lyric in event["notes"][0].get("lyrics", ()):
            if lyric["extend"]:
                later = [t for t, verse, *_ in stored if verse == lyric["verse"]]
                stop = min([t for t in later if t > event["time"]], default=max(onsets) + 1)
                inside = [t for t in onsets if event["time"] < t < stop]
                states = ["start", *["continue"] * (len(inside) - 1), "stop"]
                times = [event["time"], *inside]
                extends += [(t, lyric["verse"], s) for t, s in zip(times, states, strict=True)]
    found = [
        (note["time"], int(lyric.get("number")), lyric)
        for note in read.notes
        for lyric in note["node"].findall("lyric")
    ]
    assert sorted(stored) == sorted(
        (time, verse, lyric.findtext("syllabic"), lyric.findtext("text"))
        for time, verse, lyric in found
        if lyric.find("text") is not None
    )
    assert sorted(extends) == sorted(
        (time, verse, lyric.find("extend").get("type"))
        for time, verse, lyric in found
        if lyric.find("extend") is not None
    )
    assert sorted(stored) == sorted(
        (time, lyric.number, lyric.syllabic, lyric.text)
        for _, time, item in read.columns()
        for lyric in item.lyrics
        if lyric.text
    )


def test_names_and_credits_reach_the_header(reader):
    """Title, subtitle, opus, composer, arranger and Part names are all stated."""
    metadata = {
        "title": "Suite <&>",
        "subtitle": "Gigue",
        "composer": "A. Composer",
        "arranger": "B. Arranger",
        "opus": "Op. 7",
    }
    violin = _part("Violin I", VIOLIN, _voice(_rest(1)), definition={"abbreviation": "Vln. I"})
    stored = {"total_bars": 1, "created_at": 0, "modified_at": 0, "tags": []}
    _, read = reader.read([violin], metadata={**stored, **metadata})
    header = read.score.metadata
    assert (header.title, header.movementName, header.number) == ("Suite <&>", "Gigue", "Op. 7")
    assert (header.composer, header.arranger) == ("A. Composer", "B. Arranger")
    (part,) = read.staves
    assert (part.partName, part.partAbbreviation) == ("Violin I", "Vln. I")


def _chord(root, quality, **fields):
    pitch = _note(root)["pitch"]
    return {"type": "chord_symbol", "root": pitch, "quality": quality, **fields}


def test_transposing_parts_are_written_for_their_player(reader):
    """Notes, keys, trill accidentals and harmony move together, and sound as stored."""
    shifts = {CLARINET: -2, HORN: -7, ALTO_SAX: -9, PICCOLO: 12, DOUBLE_BASS: -12}
    trill = {**_ornament(0, interval=2), "accidental": 0}
    harmony = _chord("Bb4", "maj7", bass=_note("D4")["pitch"])
    parts = [
        _part(
            f"Part {instrument}",
            instrument,
            _voice(
                harmony,
                _group(HALF, _note("D4", ornament=trill)),
                _group(HALF, "F#4", "Bb4"),
            ),
            definition={"range": EVERY_KEY, "transposition": shift},
        )
        for instrument, shift in shifts.items()
    ]
    key = {"position": _time(1), "key": D_MAJOR}
    expected, read = reader.read(parts, key_map=[key])
    _check_notes(expected, read)
    fifths = {-2: 4, -7: 3, -9: 5, 12: 2, -12: 2}
    keys = read.state("KeySignature", lambda signature: signature.sharps)
    assert keys == [(staff, 0, fifths[shift]) for staff, shift in enumerate(shifts.values())]
    names = {0: "natural", 1: "sharp"}

    def written(shift, name):
        letter, accidental, _ = expected.pitch({"shift": shift}, _note(name)).split(":")
        return "CDEFGAB"[int(letter)], int(accidental)

    accidentals = [node.text for node in read.root.iter("accidental-mark")]
    assert accidentals == [names[written(shift, "E4")[1]] for shift in shifts.values()]
    symbols = [(symbol.root(), symbol.bass()) for symbol in _symbols(read)]
    assert [[(pitch.step, int(pitch.alter)) for pitch in symbol] for symbol in symbols] == [
        [written(shift, "Bb4"), written(shift, "D4")] for shift in shifts.values()
    ]


def _symbols(read):
    return list(read.score.recurse().getElementsByClass("ChordSymbol"))


# Every quality that a single MusicXML kind states, in each registered spelling.
QUALITIES = (
    "major minor diminished dim augmented aug sus2 sus4 sus 5 power 7 dom7 dominant7 maj7 major7 "
    "m7 min7 minor7 dim7 diminished7 m7b5 half-diminished mM7 minMaj7 aug7 +7 6 m6 9 maj9 m9 "
    "11 maj11 m11 13 maj13 m13 M maj m min \u00b0 + M7 \u03947 -7 \u00f87 m7\u266d5 \u00b07 "
    "m(maj7) m\u03947"
).split()
# These have no kind of their own.
OTHER_QUALITIES = ("add9", "69", "7b9", "7#11", "augmaj7", "7alt", "quartal")


def test_chord_symbols_sound_the_registered_quality(reader, sunny_native_module):
    """music21 realises each symbol with the pitch classes that Sunny gives its quality."""
    qualities = [*QUALITIES, *OTHER_QUALITIES]
    bars = [_voice(_chord("Eb4", quality), _group(1, "Eb4")) for quality in qualities]
    _, read = reader.read([_part("Violin", VIOLIN, *bars)])
    kinds = [node.find("kind") for node in read.root.iter("harmony")]
    assert len(kinds) == len(qualities)
    for quality, symbol in zip(QUALITIES, _symbols(read), strict=False):
        voicing = sunny_native_module.generate_chord(3, quality, 4)
        stored = {note % 12 for note in voicing.notes}
        found = set(symbol.pitchClasses)
        # Sunny voices a thirteenth without the eleventh that music21 includes.
        assert found - stored <= ({8} if "13" in quality else set()), quality
        assert stored <= found, quality
    others = kinds[len(QUALITIES) :]
    assert [(kind.text, kind.get("text")) for kind in others] == [
        ("other", quality) for quality in OTHER_QUALITIES
    ]
    assert len(read.messages) == len(OTHER_QUALITIES)
    assert all(
        f"'{quality}'" in row for quality, row in zip(OTHER_QUALITIES, read.messages, strict=True)
    )


def test_structured_harmony_keeps_numeral_key_inversion_and_degrees(reader):
    """A structured symbol keeps every field without a diagnostic."""
    key = {"fifths": 2, "mode": 0}
    degrees = [{"value": 9, "alteration": -1, "type": 0}, {"value": 5, "alteration": 1, "type": 1}]
    symbol = _chord(
        "A4",
        "7",
        roman="V65",
        numeral={"root": 5, "alteration": 0, "key": key},
        inversion=1,
        degrees=degrees,
    )
    _, read = reader.read(
        [_part("Violin", VIOLIN, _voice(_group(HALF, "A4"), symbol, _group(HALF, "C#5")))]
    )
    ((staff, time, node),) = [point for point in read.points if point[2].tag == "harmony"]
    assert (staff, time, node.findtext("inversion")) == (0, HALF, "1")
    numeral = node.find("numeral")
    assert numeral.find("numeral-root").attrib == {"text": "V65"}
    assert [numeral.findtext(f".//numeral-{field}") for field in ("root", "fifths", "mode")] == [
        "5",
        "2",
        "major",
    ]
    assert node.findtext("kind") == "dominant"
    assert [[child.text for child in degree] for degree in node.findall("degree")] == [
        ["9", "-1", "add"],
        ["5", "1", "alter"],
    ]
    assert read.messages == []


# --- Unpitched Parts, losses and refusals ------------------------------------------------


def test_unpitched_parts_state_a_position_and_the_key_they_strike(reader):
    """An unpitched note is not given a pitch, and its MIDI key is kept."""
    names = ("D4", "C#3", "D4")
    snare = _part(
        "Snare", SNARE_DRUM, _voice(*(_group(QUARTER, name) for name in names), _rest(QUARTER))
    )
    _, read = reader.read([snare])
    notes = [item for _, _, item in read.columns()]
    assert [item.classes[0] for item in notes] == ["Unpitched"] * 3
    assert [item.displayPitch().nameWithOctave for item in notes] == ["D4", "C3", "D4"]
    keys = {
        node.get("id"): int(node.findtext("midi-unpitched")) - 1
        for node in read.root.iter("midi-instrument")
    }
    used = [node.get("id") for node in read.root.findall(".//note/instrument")]
    assert [keys[identity] for identity in used] == [62, 49, 62]


def test_state_without_a_musicxml_form_is_reported(reader):
    """Attack and release velocities, scales and unwritable graces are named in the report."""
    loud = _note("C5", velocity={"value": 101}, release_velocity=12)
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(
            _group(HALF, loud),
            _grace(Fraction(1, 12), APPOGGIATURA, "D5"),
            _group(Fraction(5, 12), "E5"),
        ),
    )
    scale = _key("E", 0, 1, [0, 1, 4, 5, 7, 8, 11], "My scale")
    _, read = reader.read([violin], key_map=[{"position": _time(1), "key": scale}])
    reasons = ("attack velocity", "release velocity", "'My scale'", "grace note", "note value")
    assert all(any(reason in row for row in read.messages) for reason in reasons), read.messages


@pytest.mark.parametrize(
    "instrument, name", [(VIOLIN, "C-1"), (PICCOLO, "C0"), (DOUBLE_BASS, "C9")]
)
def test_an_octave_musicxml_cannot_number_is_refused(reader, instrument, name):
    """MusicXML numbers octaves 0 to 9; a written pitch outside them is never emitted."""
    note = {**_note("C4"), "pitch": {"letter": 0, "accidental": 0, "octave": int(name[1:])}}
    part = _part("Part", instrument, _voice(_group(1, note)), definition={"range": EVERY_KEY})
    with pytest.raises(AssertionError, match="compile_to_musicxml failed"):
        reader.read([part])


def test_slurs_open_in_more_voices_than_musicxml_can_number(reader):
    """Sixteen concurrent slurs are drawn; the seventeenth is reported."""
    bars = [
        [_voice(_group(1, "C4", **{end: True}), index=index) for index in range(17)]
        for end in ("slur_start", "slur_end")
    ]
    _, read = reader.read([_part("Violin", VIOLIN, *bars)])
    assert len(read.pairs("slur")) == 16
    assert len(read.messages) == 1 and "<slur>" in read.messages[0]


def test_text_that_xml_cannot_carry_is_replaced_and_reported(reader):
    """Markup and any script survive; control characters become U+FFFD."""
    texts = ('<b> & "c"', "\u00e9\u5f26\U0001f3b5", "a\tb\nc", "\x01x\x0b", "\ufffex\uffff")
    voice = _voice(*(_direction("text", text=text) for text in texts), _group(1, "C5"))
    _, read = reader.read([_part("Bell\x07", VIOLIN, voice)])
    words = [node.text for _, _, node in read.directions("words")]
    assert words == [*texts[:3], "\ufffdx\ufffd", "\ufffdx\ufffd"]
    assert read.root.findtext("part-list/score-part/part-name") == "Bell\ufffd"
    assert len(read.messages) == 1 and "U+FFFD" in read.messages[0]


# --- MIDI ------------------------------------------------------------------------------


def test_mido_reads_the_stored_music_from_the_midi_export(tmp_path, monkeypatch):
    """Notes, tempos, metres, keys and pedals have their exact stored times."""
    parts, changes = staves_score()
    score, exported = ScoreExporter(tmp_path, monkeypatch).export(
        "score_export_midi", parts, **changes
    )
    midi = mido.MidiFile(file=io.BytesIO(base64.b64decode(exported["midi_base64"])))
    tick, notes, sounding, state = 0, [], {}, defaultdict(list)
    for message in midi.tracks[0]:
        tick += message.time
        time = Fraction(tick, 4 * midi.ticks_per_beat)
        if message.type == "note_on":
            sounding[message.channel, message.note] = time
        elif message.type == "note_off":
            start = sounding.pop((message.channel, message.note))
            notes.append((message.channel, start, message.note, time - start))
        else:
            state[message.type].append((time, message))
    assert not sounding
    expected = Expected(score)
    for event in expected.events:
        event["shift"] = 0
    channels = (0, 0, 1, 9)
    stored = []
    for staff, start, pitch, length in expected.sounds():
        letter, accidental, octave = map(int, pitch.split(":"))
        key = 12 * octave + 12 + (0, 2, 4, 5, 7, 9, 11)[letter] + accidental
        stored.append((channels[staff], start, key, length))
    assert sorted(notes) == sorted(stored)

    bars = expected.bar_starts[0]
    middle = bars[3] + HALF
    assert [
        (time, message.numerator, message.denominator) for time, message in state["time_signature"]
    ] == [(bars[0], 4, 4), (bars[1], 3, 4), (bars[2], 5, 8), (bars[3], 4, 4)]
    keys = [(time, message.key) for time, message in state["key_signature"]]
    assert keys == [(bars[0], "Bb"), (bars[1], "Am"), (bars[2], "G"), (middle, "D")]
    tempos = {time: message.tempo for time, message in state["set_tempo"]}
    # Microseconds in a quarter; the linear transition fills bars 2 and 3.
    assert [tempos[time] for time in (*bars[:2], bars[3], middle)] == [
        500_000,
        round(60_000_000 / 138.75),
        1_000_000,
        500_000,
    ]
    ramp = [tempo for time, tempo in sorted(tempos.items()) if bars[1] <= time <= bars[3]]
    assert ramp == sorted(ramp) and len(ramp) > 100
    pedal = [(time, m.channel, m.control, m.value) for time, m in state["control_change"]]
    assert pedal == [
        (bars[0], 0, 64, 127),
        (bars[3], 0, 64, 0),
        (bars[4], 0, 67, 127),
        (bars[5], 0, 67, 0),
    ]


def test_mido_reads_a_pedal_release_at_the_score_end(tmp_path, monkeypatch):
    """The release stands on the last tick of the music, before the track ends."""
    parts, changes = end_marks_score("final_bar")
    _, exported = ScoreExporter(tmp_path, monkeypatch).export("score_export_midi", parts, **changes)
    midi = mido.MidiFile(file=io.BytesIO(base64.b64decode(exported["midi_base64"])))
    tick, pedal, note_ends = 0, [], []
    for message in midi.tracks[0]:
        tick += message.time
        if message.type == "control_change":
            pedal.append((tick, message.control, message.value))
        elif message.type == "note_off":
            note_ends.append(tick)
    end = 7 * midi.ticks_per_beat
    assert pedal == [(2 * midi.ticks_per_beat, 64, 127), (end, 64, 0)]
    assert max(note_ends) == end
    assert (tick, message.type) == (end, "end_of_track")


@pytest.mark.parametrize("sounding", [Fraction(1, 4), None])
def test_mido_reads_the_silence_that_ends_the_score(tmp_path, monkeypatch, sounding):
    """The track lasts to the Score end, however early the last note stops."""
    notes = [_group(sounding, "C5"), _rest(Fraction(3, 4))] if sounding else [_rest(1)]
    exporter = ScoreExporter(tmp_path, monkeypatch)
    parts = [_part("Violin", VIOLIN, _voice(*notes), _voice(_rest(1)))]
    _, exported = exporter.export("score_export_midi", parts)
    midi = mido.MidiFile(file=io.BytesIO(base64.b64decode(exported["midi_base64"])))
    assert sum(message.time for message in midi.tracks[0]) == 8 * midi.ticks_per_beat
    with exporter.process.start() as client:
        _call(client, "workspace_open", path=exporter.process.path)
        events = _call(client, "score_compile_to_midi", score_id=1, ppq=96)
    assert events["end_tick"] == 8 * 96


# --- Edits -----------------------------------------------------------------------------


def test_marks_at_the_score_end_follow_edits_through_the_server(tmp_path, monkeypatch):
    """Bars added and deleted over MCP place the marks, and undo puts them back."""
    exporter = ScoreExporter(tmp_path, monkeypatch)
    parts, changes = end_marks_score("final_bar")
    exporter.export("score_compile_to_lilypond", parts, **changes)

    def marks(client):
        score = _call(client, "score_get_json", score_id=1)
        return [
            (measure["bar_number"], _fraction(event["offset"]), event["direction_type"])
            for measure in score["parts"][0]["measures"]
            for voice in measure["voices"]
            for event in voice["events"]
            if event.get("direction_type") in (6, 10, 12)
        ]

    def at(bar, offset):
        return [(bar, offset, kind) for kind in (10, 6, 12)]

    stored = at(2, Fraction(3, 4))
    # Only the final barline goes on to the new end. The ottava and the pedal close bar 2.
    appended = [(3, Fraction(0), 10), (3, Fraction(0), 12), (4, Fraction(3, 4), 6)]
    with exporter.process.start() as client:
        _call(client, "workspace_open", path=exporter.process.path)
        assert marks(client) == stored
        for tool, arguments, moved in (
            ("score_insert_measures", {"after_bar": 2, "count": 2}, appended),
            ("score_delete_measures", {"bar": 2, "count": 1}, at(1, Fraction(1))[1:]),
        ):
            _call(client, tool, score_id=1, **arguments)
            assert marks(client) == moved
            _call(client, "score_undo", score_id=1)
            assert marks(client) == stored
        _call(client, "score_insert_measures", score_id=1, after_bar=2, count=1)
        _call(client, "workspace_save", path=exporter.process.path)
    with exporter.process.start() as client:
        _call(client, "workspace_open", path=exporter.process.path)
        assert marks(client) == [
            (3, Fraction(0), 10),
            (3, Fraction(0), 12),
            (3, Fraction(3, 4), 6),
        ]


@pytest.mark.parametrize(
    ("tool", "arguments", "bars"),
    [
        ("score_delete_measures", {"bar": 4, "count": 1}, 4),
        ("score_delete_measures", {"bar": 4, "count": 2}, 3),
        (
            "score_delete_region",
            {"region": {"start": {"bar": 4}, "end": {"bar": 6}}},
            5,
        ),
    ],
)
def test_what_ends_before_a_deletion_stays_through_the_server(
    reader, tmp_path, tool, arguments, bars
):
    """An ottava, a pedal and a repeat over bars 1 to 3 outlive every later bar."""
    parts, changes = staves_score()
    _, whole = reader.read(parts, **changes)
    kept = [("octave-shift", HALF, "down 8", "stop 8"), ("pedal", Fraction(0), "start", "stop")]
    if "region" in arguments:
        for time in arguments["region"].values():
            time.update(beat_n=0, beat_d=1)
    with reader.process.start() as client:
        _call(client, "workspace_open", path=reader.process.path)
        _call(client, tool, score_id=1, **arguments)
        exported = _call(client, "score_compile_to_musicxml", score_id=1)
        drawn = _call(client, "score_compile_to_lilypond", score_id=1)["ly"]
    assert list(reader.schema.iter_errors(exported["xml"].encode())) == []
    read = Read(exported["xml"], [])
    end = whole.bar_starts[0][3]
    assert len(read.bar_starts[0]) == bars + 1
    for name, start, *kinds in kept:
        assert [row[1:] for row in _point_spans(read, name)][0] == (start, end, *kinds)
        assert _point_spans(read, name) == _point_spans(whole, name)
    repeats = [
        time for staff, time, node in read.points if staff == 0 and node.find("repeat") is not None
    ]
    assert repeats == [end]
    assert drawn.count("\\sustainOn") == drawn.count("\\sustainOff") == 1
    assert drawn.count("\\ottava #0") == 2
