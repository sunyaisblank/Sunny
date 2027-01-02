"""Export Scores through the stdio server and compare them with what LilyPond engraves.

SUNNY_LILYPOND_COMMAND selects an actual LilyPond 2.24. A Score engraver loaded
beside each untouched export reports LilyPond's own noteheads, spanners and
marks. The expected facts are worked out from the stored Score alone; no test
reads the exported text.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
from collections import defaultdict
from fractions import Fraction
from pathlib import Path

import pytest
from test_mcp_workspace_workflow import WorkspaceProcess, _call, _lilypond_command

LISTENER = Path(__file__).with_name("lilypond_listener.ily")

VIOLIN, CELLO, CLARINET, SNARE_DRUM, PIANO, SOPRANO = 0, 2, 16, 39, 47, 51
TREBLE, BASS, ALTO, TENOR, PERCUSSION, TAB = range(6)
ACCIACCATURA, APPOGGIATURA = range(2)
GLISSANDO_START, GLISSANDO_END = 16, 17
LETTERS = "CDEFGAB"
SEMITONES = (0, 2, 4, 5, 7, 9, 11)
# By written-to-sounding transposition: the letter steps and semitones up to written pitch.
WRITTEN = {0: (0, 0), -2: (1, 2), -7: (4, 7), -9: (5, 9), -12: (7, 12), 12: (-7, -12)}

# The clef glyph and the staff position LilyPond gives each stored Clef.
CLEFS = {
    TREBLE: "clefs.G -2",
    BASS: "clefs.F 2",
    ALTO: "clefs.C 0",
    TENOR: "clefs.C 2",
    PERCUSSION: "clefs.percussion 0",
    TAB: "clefs.tab 0",
}
DYNAMICS = "pppp ppp pp p mp mf f ff fff ffff fp sfz sfp rfz".split()
# ArticulationType, in order: a script, a dynamic, a visible text or a glissando.
ARTICULATIONS = (
    ("Script", "staccato"),
    ("Script", "staccatissimo"),
    ("Script", "tenuto"),
    ("Script", "portato"),
    ("Script", "accent"),
    ("Script", "marcato"),
    ("DynamicText", "sfz"),
    ("DynamicText", "fp"),
    ("Script", "fermata"),
    ("Script", "trill"),
    ("Script", "mordent"),
    ("Script", "upmordent"),
    ("Script", "turn"),
    ("Script", "reverseturn"),
    ("TextScript", "trem."),
    ("Script", "flageolet"),
    None,
    None,
    ("Script", "snappizzicato"),
    ("Script", "downbow"),
    ("Script", "upbow"),
    ("Script", "open"),
    ("Script", "stopped"),
    ("TextScript", "muted"),
    ("TextScript", "bend up"),
    ("TextScript", "bend down"),
)
ORNAMENTS = ("trill", "mordent", "upmordent", "turn", "reverseturn", "prallprall")
ARPEGGIO = 6
NOTE_HEADS = (
    "default 0",
    "diamond 0",
    "cross 0",
    "slash 0",
    "triangle 0",
    "xcircle 0",
    "default 0",
    "default -2",
)


# --- Authoring -----------------------------------------------------------------


def _beat(value):
    value = Fraction(value)
    return {"num": value.numerator, "den": value.denominator}


def _time(bar, beat=0):
    return {"bar": bar, "beat": _beat(beat)}


def _note(name, **fields):
    """Read a pitch such as Bb4 and attach any stored Note fields."""
    accidental = name.count("#") - name.count("b")
    pitch = {"letter": LETTERS.index(name[0]), "accidental": accidental, "octave": int(name[-1])}
    return {"pitch": pitch, "velocity": {"value": 0}, "release_velocity": 64, **fields}


def _group(duration, *notes, **fields):
    """Build a NoteGroup from pitch names or complete Notes."""
    return {
        "type": "note_group",
        "duration": _beat(duration),
        "notes": [_note(note) if isinstance(note, str) else note for note in notes],
        **fields,
    }


def _grace(duration, kind, *names, **fields):
    glissando = fields.pop("articulation", None)
    mark = {} if glissando is None else {"articulation": glissando}
    return _group(duration, *(_note(name, grace=kind, **mark) for name in names), **fields)


def _technical(kind, **fields):
    return {"type": kind, "slide_direction": 0, "vibrato_speed": 1, **fields}


def _ornament(kind, arpeggio=2, interval=0):
    return {"type": kind, "trill_interval": interval, "arpeggio_direction": arpeggio}


def _rest(duration, visible=True, **fields):
    return {"type": "rest", "duration": _beat(duration), "visible": visible, **fields}


def _direction(name, **fields):
    names = (
        "text tempo_text clef coda segno double_bar final_bar repeat_start repeat_end "
        "ottava_start ottava_end pedal_down pedal_up breath caesura"
    ).split()
    return {"type": "direction", "direction_type": names.index(name), **fields}


def _tuplet(identity, actual, normal, unit, nested_in=None):
    context = {"id": identity, "actual": actual, "normal": normal, "normal_type": _beat(unit)}
    if nested_in:
        context["nested_in"] = nested_in
    return {"tuplet_context": context}


def _voice(*events, index=0, staff=0, beams=()):
    """Place events end to end; a point event takes the time reached so far."""
    voice = {"voice_index": index, "staff_index": staff, "events": []}
    offset = Fraction(0)
    for event in events:
        voice["events"].append({**event, "offset": _beat(offset)})
        if "duration" in event:
            offset += Fraction(event["duration"]["num"], event["duration"]["den"])
    if beams:
        voice["beam_groups"] = [{"members": members} for members in beams]
    return voice


def _bars(*bars):
    """Number the bars; each is one voice, or a list of voices."""
    return [
        {"bar_number": number, "voices": bar if isinstance(bar, list) else [bar]}
        for number, bar in enumerate(bars, 1)
    ]


class ScoreExporter:
    """Author a complete Score document and export it."""

    def __init__(self, directory, monkeypatch):
        """Keep one workspace."""
        self.directory = directory
        self.process = WorkspaceProcess(directory, monkeypatch)

    def _store(self, score, parts, changes):
        """Write the authored parts into the saved document with fresh identities."""
        events = beams = 0
        tuplets = set()
        for part, authored in zip(score["parts"], parts, strict=True):
            part["definition"].update(authored.get("definition", {}))
            part["measures"] = authored["measures"]
            part.update(authored.get("fields", {}))
            for measure in part["measures"]:
                for voice in measure["voices"]:
                    for event in voice["events"]:
                        events += 1
                        event["id"] = events
                        if "tuplet_context" in event:
                            tuplets.add(event["tuplet_context"]["id"])
                    measured = [event for event in voice["events"] if "duration" in event]
                    for group in voice.get("beam_groups", ()):
                        beams += 1
                        group["id"] = beams
                        members = [measured[index] for index in group.pop("members")]
                        group["event_ids"] = [event["id"] for event in members]
                        for event in members:
                            if event["type"] == "note_group":
                                event["beam_group"] = beams
        score.update(changes)
        return {
            "beams": list(range(1, beams + 1)),
            "events": list(range(1, events + 1)),
            "parts": [part["id"] for part in score["parts"]],
            "sections": [],
            "tuplets": sorted(tuplets),
        }

    def export(self, tool, parts, **changes):
        """Store the authored Score and return it with the result of one compile tool."""
        with self.process.start() as client:
            _call(
                client,
                "score_create",
                title="Engraving",
                total_bars=len(parts[0]["measures"]),
                parts=[
                    {"name": part["name"], "instrument_type": part["instrument"]} for part in parts
                ],
            )
            _call(client, "workspace_save", path=self.process.path)
            workspace = json.loads(self.process.main.read_text(encoding="utf-8"))
            document = workspace["scores"][0]["document"]
            identities = self._store(document, parts, changes)
            document["identity_reservations"] = identities
            workspace["namespace_history"]["scores"][0]["identities"] = identities
            # Version 3 refuses an edited file; the same content is read as one document.
            assert workspace.pop("works") == []
            del workspace["digest"]
            workspace["corpus"]["works"] = {}
            workspace["version"] = 2
            self.process.main.write_text(json.dumps(workspace), encoding="utf-8")
            _call(client, "workspace_open", path=self.process.path)
            score = _call(client, "score_get_json", score_id=1)
            exported = _call(client, tool, score_id=1)
        assert [part["measures"] for part in score["parts"]] == [
            part["measures"] for part in document["parts"]
        ]
        return score, exported


class Engraver(ScoreExporter):
    """Have LilyPond read the export."""

    def __init__(self, command, directory, monkeypatch):
        """Keep one workspace and one LilyPond working directory."""
        super().__init__(directory, monkeypatch)
        self.command = _lilypond_command(command, directory)

    def engrave(self, parts, **changes):
        """Return the stored Score and the facts LilyPond reports about its export."""
        score, exported = self.export("score_compile_to_lilypond", parts, **changes)
        (self.directory / "score.ly").write_text(exported["ly"], encoding="utf-8")
        shutil.copyfile(LISTENER, self.directory / LISTENER.name)
        read = subprocess.run(
            [
                *self.command,
                "--loglevel=WARNING",
                f"-dinclude-settings={LISTENER.name}",
                "--svg",
                "--output=score",
                "score.ly",
            ],
            cwd=self.directory,
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )
        assert (read.returncode, read.stderr) == (0, ""), read.stderr
        engraved = Engraved(self.directory)
        assert engraved.undrawn() == []
        overlaps = self.directory / "overlaps.tsv"
        assert not overlaps.exists() or overlaps.read_text() == "", "marks are misplaced"
        return score, engraved


@pytest.fixture
def engraver(tmp_path, monkeypatch):
    """Engrave with the configured program, or skip."""
    configured = os.environ.get("SUNNY_LILYPOND_COMMAND")
    if not configured:
        pytest.skip("SUNNY_LILYPOND_COMMAND selects an actual LilyPond 2.24 parser")
    return Engraver(configured, tmp_path, monkeypatch)


# --- What LilyPond engraved ------------------------------------------------------


class Engraved:
    """The listener's record: every fact is (staff, main time, grace time, ...)."""

    def __init__(self, directory):
        """Read the lines written by the Score engraver."""
        self.rows = defaultdict(list)
        pages = [page.read_text(encoding="utf-8") for page in directory.glob("score*.svg")]
        drawn = {found for page in pages for found in re.findall(r'id="(listened-\d+)"', page)}
        for line in (directory / "engraved.tsv").read_text(encoding="utf-8").splitlines():
            name, staff, lane, *times, details, identity = line.split("\t")
            start, grace, end, end_grace = (None if t == "-" else Fraction(t) for t in times)
            self.rows[name].append(
                {
                    "staff": None if staff == "-" else int(staff),
                    "lane": lane,
                    "start": (start, grace),
                    "end": (end, end_grace),
                    "details": details,
                    "drawn": identity in drawn,
                }
            )
        lengths = directory / "drawn.tsv"
        self.glissando_lengths = (
            [float(line) for line in lengths.read_text().split()] if lengths.exists() else []
        )

    def undrawn(self):
        """Return what LilyPond kept but put on no page, except unchanged staff state."""
        return [
            (name, row["staff"], row["start"], row["details"])
            for name, rows in self.rows.items()
            for row in rows
            if not row["drawn"] and name not in ("Clef", "KeySignature", "TimeSignature")
        ]

    def items(self, name):
        """Return the time and details of each item."""
        return sorted((row["staff"], row["start"], row["details"]) for row in self.rows[name])

    def spanners(self, name):
        """Return both ends and the details of each spanner."""
        return sorted(
            (row["staff"], row["start"], row["end"], row["details"]) for row in self.rows[name]
        )

    def changes(self, name):
        """Return an item that restates staff state only where the state changes."""
        result = []
        current = {}
        for row in sorted(self.rows[name], key=lambda row: (row["staff"], row["start"])):
            staff, details = row["staff"], row["details"]
            if current.get(staff, "") != details:
                # A signature without accidentals prints as naturals alone.
                assert row["drawn"] or not details, (name, staff, row["start"])
                result.append((staff, row["start"], details))
            current[staff] = details
        return result

    def marks(self, name):
        """Return Score-level marks in time order."""
        rows = [(row["lane"], row["start"], row["details"]) for row in self.rows[name]]
        return sorted(rows, key=lambda row: row[1])

    def heads(self):
        """Return the main-time heads as (staff, time, pitch) -> (length, look)."""
        result = {}
        for staff, start, details in self.items("NoteHead"):
            pitch, length, _, _, *look = details.split()
            if start[1] == 0:
                assert (staff, start[0], pitch) not in result
                result[staff, start[0], pitch] = (Fraction(length), " ".join(look))
        return result

    def graces(self):
        """Return each grace head with its slash."""
        slashed = {
            (staff, start) for staff, start, details in self.items("Flag") if details == "grace"
        }
        return sorted(
            (
                staff,
                start,
                details.split()[0],
                Fraction(details.split()[1]),
                (staff, start) in slashed,
            )
            for staff, start, details in self.items("NoteHead")
            if start[1] != 0
        )

    def ties(self):
        """Return each tie as (staff, start, end, pitch); both ends name one pitch."""
        result = []
        for staff, start, end, details in self.spanners("Tie"):
            left, right = details.split()
            assert left == right
            result.append((staff, start[0], end[0], left))
        return result

    def sounds(self):
        """Join tied heads into sounding notes: (staff, start, pitch, length)."""
        heads = self.heads()
        following = {(staff, start, pitch): end for staff, start, end, pitch in self.ties()}
        continued = {(staff, end, pitch) for staff, _, end, pitch in self.ties()}
        result = []
        for (staff, start, pitch), (length, _) in heads.items():
            if (staff, start, pitch) in continued:
                continue
            time = start
            while (staff, time, pitch) in following:
                assert following[staff, time, pitch] == time + heads[staff, time, pitch][0]
                time = following[staff, time, pitch]
                length += heads[staff, time, pitch][0]
            result.append((staff, start, pitch, length))
        return sorted(result)


# --- What the Score says ----------------------------------------------------------


class Expected:
    """The same facts worked out from the stored Score."""

    def __init__(self, score):
        """Place every event at its absolute time, staff and written pitch."""
        self.score = score
        self.events = []
        self.bar_starts = []
        self.staves = []
        for part in score["parts"]:
            first_staff = len(self.staves)
            starts = [Fraction(0)]
            for measure in part["measures"]:
                metre = measure.get("local_time") or self.metre(measure["bar_number"])
                starts.append(starts[-1] + Fraction(sum(metre["groups"]), metre["denominator"]))
                for voice in measure["voices"]:
                    for event in voice["events"]:
                        self.events.append(
                            {
                                **event,
                                "part": part["id"],
                                "voice": voice["voice_index"],
                                "staff": first_staff + voice["staff_index"],
                                "time": starts[-2] + _fraction(event["offset"]),
                                "shift": part["definition"]["transposition"],
                            }
                        )
            for _ in range(part["definition"]["staff_count"]):
                self.staves.append(part)
                self.bar_starts.append(starts)
        self.graces_at = defaultdict(Fraction)
        for event in self.groups():
            if self.is_grace(event):
                length = _fraction(event["duration"])
                self.graces_at[event["time"]] = max(self.graces_at[event["time"]], length)

    def metre(self, bar):
        """Return the global metre in force."""
        return [entry for entry in self.score["time_map"] if entry["bar"] <= bar][-1]

    def groups(self):
        """Return the NoteGroups in document order."""
        return [event for event in self.events if event["type"] == "note_group"]

    @staticmethod
    def is_grace(event):
        """Whether a NoteGroup is a grace."""
        return "grace" in event["notes"][0]

    def written(self, event):
        """Return the written length: sounding length times every enclosing ratio."""
        contexts = {
            other["tuplet_context"]["id"]: other["tuplet_context"]
            for other in self.events
            if "tuplet_context" in other
        }
        length = _fraction(event["duration"])
        context = event.get("tuplet_context")
        while context:
            length *= Fraction(context["actual"], context["normal"])
            context = contexts.get(context.get("nested_in"))
        return length

    def moment(self, event):
        """Return where LilyPond places the event: a grace precedes its main time."""
        length = _fraction(event["duration"]) if self.is_grace(event) else Fraction(0)
        return (event["time"], -length)

    def state_moment(self, time):
        """Return when staff state changes: before any grace at that time."""
        return (time, -self.graces_at.get(time, Fraction(0)))

    @staticmethod
    def pitch(event, note):
        """Return the pitch the player reads."""
        letter, accidental, octave = (
            note["pitch"][field] for field in ("letter", "accidental", "octave")
        )
        steps, semitones = WRITTEN[event["shift"]]
        written = SEMITONES[letter] + accidental + 12 * octave + semitones
        octave, letter = divmod(7 * octave + letter + steps, 7)
        accidental = written - SEMITONES[letter] - 12 * octave
        return f"{letter}:{accidental}:{octave}"

    def pitches(self, event):
        """Return the pitches of a whole column."""
        return ",".join(sorted(self.pitch(event, note) for note in event["notes"]))

    def graces(self):
        """Return each grace note with its slash."""
        return sorted(
            (
                event["staff"],
                self.moment(event),
                self.pitch(event, note),
                _fraction(event["duration"]),
                note["grace"] == ACCIACCATURA,
            )
            for event in self.groups()
            if self.is_grace(event)
            for note in event["notes"]
        )

    def ties(self):
        """Return each stored tie."""
        return sorted(
            (
                event["staff"],
                event["time"],
                event["time"] + _fraction(event["duration"]),
                self.pitch(event, note),
            )
            for event in self.groups()
            for note in event["notes"]
            if note.get("tie_forward")
        )

    def sounds(self):
        """Join tied notes of one voice into sounding notes."""
        result = []
        open_notes = {}
        for event in self.groups():
            if self.is_grace(event):
                continue
            for note in event["notes"]:
                key = (event["part"], event["voice"], self.pitch(event, note))
                sound = open_notes.pop(key, None)
                if sound is None:
                    sound = [event["staff"], event["time"], key[2], Fraction(0)]
                    result.append(sound)
                sound[3] += _fraction(event["duration"])
                if note.get("tie_forward"):
                    open_notes[key] = sound
        assert not open_notes
        return sorted(tuple(sound) for sound in result)

    def slurs(self):
        """Pair the slur endpoints of each voice."""
        result = []
        active = {}
        for event in self.groups():
            key = (event["part"], event["voice"])
            if event.get("slur_end"):
                start = active.pop(key)
                ends = f"{self.pitches(start)} {self.pitches(event)}"
                result.append((start["staff"], self.moment(start), self.moment(event), ends))
            if event.get("slur_start"):
                active[key] = event
        assert not active
        return sorted(result)

    def glissandi(self):
        """Pair the single notes that start and end each glissando."""
        result = []
        active = {}
        for event in self.groups():
            key = (event["part"], event["voice"])
            for note in event["notes"]:
                if note.get("articulation") == GLISSANDO_END:
                    start, pitch = active.pop(key)
                    ends = f"{pitch} {self.pitch(event, note)}"
                    result.append((start["staff"], self.moment(start), self.moment(event), ends))
            for note in event["notes"]:
                if note.get("articulation") == GLISSANDO_START:
                    active[key] = (event, self.pitch(event, note))
        assert not active
        return sorted(result)

    def note_marks(self):
        """Return every per-note script, digit, text, bend and dynamic with its owner."""
        marks = defaultdict(list)
        for event in self.groups():
            column = self.pitches(event)
            dynamics = []
            for note in event["notes"]:
                owner = self.pitch(event, note) if len(event["notes"]) > 1 else column
                where = (event["staff"], self.moment(event))
                if "dynamic" in note:
                    dynamics.append(DYNAMICS[note["dynamic"]])
                if "articulation" in note and ARTICULATIONS[note["articulation"]]:
                    kind, text = ARTICULATIONS[note["articulation"]]
                    if kind == "DynamicText":
                        dynamics.append(text)
                    else:
                        text = f"{text} {owner}" if kind == "Script" else text
                        marks[kind].append((*where, text))
                if "ornament" in note and note["ornament"]["type"] != ARPEGGIO:
                    name = ORNAMENTS[note["ornament"]["type"]]
                    marks["Script"].append((*where, f"{name} {owner}"))
                for technical in note.get("technical", ()):
                    self._technical_mark(marks, event, where, owner, technical)
                if note.get("notation_head") == 6:
                    marks["TextScript"].append((*where, "square notehead"))
            # One dynamic can be native at one onset; the others stay visible as text.
            for index, dynamic in enumerate(dict.fromkeys(dynamics)):
                marks["TextScript" if index else "DynamicText"].append((*where, dynamic))
        return {kind: sorted(found) for kind, found in marks.items()}

    def _technical_mark(self, marks, event, where, owner, technical):
        kind = technical["type"]
        cents = technical.get("bend_cents")
        number = technical.get("number", 0)
        texts = {
            1: f"string {number}",
            2: f"position {number}",
            3: technical.get("pattern"),
            5: "slide "
            + ("into", "out of", "ascending", "descending")[technical["slide_direction"]],
            6: "hammer-on",
            7: "pull-off",
            8: f"bend {cents} cents",
            9: ("slow vibrato", "vibrato", "fast vibrato", "non vibrato")[
                technical["vibrato_speed"]
            ],
        }
        if kind == 0:
            for finger in technical["fingering"]:
                marks["Fingering"].append((*where, f"{finger} {owner}"))
        elif kind == 1 and number <= 9:
            marks["StringNumber"].append((*where, f"{number} {owner}"))
        elif kind == 8 and len(event["notes"]) == 1:
            marks["BendAfter"].append((*where, f"{Fraction(cents, 100)} {owner}"))
        elif kind in (4, 10):  # A breath or caesura follows its note.
            after = event["time"] + _fraction(event["duration"])
            sign = "breathing-event" if kind == 4 else "caesura-event"
            marks["BreathingSign"].append((event["staff"], self.state_moment(after), sign))
        else:
            marks["TextScript"].append((*where, texts[kind]))

    def heads(self):
        """Return the look of each stored note that starts a written head."""
        return {
            (event["staff"], event["time"], self.pitch(event, note)): NOTE_HEADS[
                note.get("notation_head", 0)
            ]
            for event in self.groups()
            if not self.is_grace(event)
            for note in event["notes"]
        }

    def rests(self):
        """Return each printed rest."""
        return sorted(
            (event["staff"], event["time"], self.written(event))
            for event in self.events
            if event["type"] == "rest" and event["visible"]
        )

    def tuplets(self):
        """Return each stored tuplet's first and last member and its ratio."""
        spans = {}
        contexts = {
            event["tuplet_context"]["id"]: event["tuplet_context"]
            for event in self.events
            if "tuplet_context" in event
        }
        for event in self.events:
            context = event.get("tuplet_context")
            while context:
                end = event["time"]
                ratio = f"{context['actual']}/{context['normal']}"
                start = spans.get(context["id"], (0, event["time"]))[1]
                spans[context["id"]] = (event["staff"], start, end, ratio)
                context = contexts.get(context.get("nested_in"))
        return sorted(spans.values())


def _fraction(value):
    return Fraction(value["num"], value["den"])


def _check_notes(expected, engraved):
    """Compare every sound, tie, grace, slur, glissando and barline."""
    assert engraved.sounds() == expected.sounds()
    # A length without one written value adds ties inside its own note only.
    onsets = {(event["staff"], event["time"]) for event in expected.groups()}
    ties = [tie for tie in engraved.ties() if (tie[0], tie[2]) in onsets]
    assert [(staff, end, pitch) for staff, _, end, pitch in ties] == [
        (staff, end, pitch) for staff, _, end, pitch in expected.ties()
    ]
    assert engraved.graces() == expected.graces()
    assert engraved.spanners("Slur") == expected.slurs()
    # The line leaves the last tied head of the note that starts it.
    sounds = expected.sounds()
    glissandi = []
    for staff, start, end, ends in engraved.spanners("Glissando"):
        pitch = ends.split()[0]
        owners = [
            time
            for owner_staff, time, owner_pitch, length in sounds
            if (owner_staff, owner_pitch) == (staff, pitch) and time <= start[0] < time + length
        ]
        glissandi.append((staff, start if start[1] else (owners[0], start[1]), end, ends))
    assert sorted(glissandi) == expected.glissandi()
    assert len(engraved.glissando_lengths) == len(glissandi)
    assert all(length > 1 for length in engraved.glissando_lengths)
    for staff, starts in enumerate(expected.bar_starts):
        # A barline, like all staff state, comes before the graces of its bar.
        barlines = {start for owner, start, _ in engraved.items("BarLine") if owner == staff}
        assert {expected.state_moment(start) for start in starts[1:]} <= barlines


def _check_marks(expected, engraved, **others):
    """Compare every mark a note owns; others names marks stored elsewhere."""
    marks = expected.note_marks()
    kinds = "Script Fingering StringNumber TextScript DynamicText BendAfter BreathingSign".split()
    for kind in kinds:
        found = sorted(marks.get(kind, []) + others.get(kind, []))
        assert engraved.items(kind) == found, kind
    looks = {key: look for key, (_, look) in engraved.heads().items()}
    for key, look in expected.heads().items():
        assert looks[key] == look, key


# --- Scores ------------------------------------------------------------------------


def _part(name, instrument, *bars, definition=None, **fields):
    return {
        "name": name,
        "instrument": instrument,
        "measures": _bars(*bars),
        "definition": definition or {},
        "fields": fields,
    }


C_MAJOR = {
    "root": {"letter": 0, "accidental": 0, "octave": 4},
    "accidentals": 0,
    "mode_intervals": [0, 2, 4, 5, 7, 9, 11],
    "mode_note_count": 7,
    "mode_name": "major",
    "mode_description": "Ionian mode",
}
D_MAJOR = {**C_MAJOR, "root": {"letter": 1, "accidental": 0, "octave": 4}, "accidentals": 2}


def _metre(bar, groups, denominator):
    return {"bar": bar, "groups": groups, "denominator": denominator, "numerator": sum(groups)}


def grace_score():
    """Return grace notes of both types in every relation to a slur, and as a glissando."""
    sixteenth, eighth = Fraction(1, 16), Fraction(1, 8)
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(  # Neither grace is slurred.
            _grace(sixteenth, ACCIACCATURA, "C5"),
            _group(Fraction(7, 16), "D5"),
            _grace(eighth, APPOGGIATURA, "E5"),
            _group(Fraction(3, 8), "D5"),
        ),
        _voice(  # Each grace starts a slur to its principal.
            _grace(sixteenth, ACCIACCATURA, "C5", slur_start=True),
            _group(Fraction(7, 16), "D5", slur_end=True),
            _grace(eighth, APPOGGIATURA, "E5", slur_start=True),
            _group(Fraction(3, 8), "D5", slur_end=True),
        ),
        _voice(  # Graces under one slur; then a grace that ends one.
            _group(Fraction(1, 4), "G4", slur_start=True),
            _grace(sixteenth, ACCIACCATURA, "C5"),
            _group(Fraction(3, 16), "B4"),
            _grace(sixteenth, APPOGGIATURA, "A4"),
            _group(Fraction(3, 16), "G4", slur_end=True),
            _group(Fraction(1, 8), "E4", slur_start=True),
            _grace(eighth, APPOGGIATURA, "F4", slur_end=True),
        ),
        _voice(  # A glissando into the principal, and a grace chord.
            _grace(sixteenth, ACCIACCATURA, "C5", articulation=GLISSANDO_START),
            _group(Fraction(7, 16), _note("G5", articulation=GLISSANDO_END)),
            _grace(eighth, APPOGGIATURA, "E5", articulation=GLISSANDO_START, slur_start=True),
            _group(Fraction(1, 8), _note("C5", articulation=GLISSANDO_END), slur_end=True),
            _grace(eighth, APPOGGIATURA, "C5", "E5"),
            _group(Fraction(1, 8), "D5", "F5"),
        ),
        _voice(  # The new clef, key and metre precede this bar's grace on every staff.
            _direction("clef", new_clef=ALTO),
            _grace(eighth, APPOGGIATURA, "B3"),
            _group(Fraction(5, 8), "C4"),
        ),
    )
    cello = _part(
        "Cello",
        CELLO,
        _voice(_group(1, "C3")),
        _voice(_group(1, "D3")),
        _voice(_group(1, "E3")),
        _voice(_group(1, "F3")),
        _voice(_grace(sixteenth, ACCIACCATURA, "A3"), _group(Fraction(11, 16), "G3")),
    )
    return [violin, cello], {
        "time_map": [_metre(1, [1] * 4, 4), _metre(5, [1] * 3, 4)],
        "key_map": [
            {"position": _time(1), "key": C_MAJOR},
            {"position": _time(5), "key": D_MAJOR},
        ],
    }


def test_grace_notes_keep_their_type_slurs_and_glissandi(engraver):
    """LilyPond draws each stored grace, and only the slurs and glissandi stored on it."""
    parts, changes = grace_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    assert len(expected.graces()) == 13 and len(expected.slurs()) == 5
    assert len(expected.glissandi()) == 2
    _check_notes(expected, engraved)
    start = expected.state_moment(Fraction(0))
    change = expected.state_moment(Fraction(4))
    assert engraved.changes("Clef") == [
        (0, start, CLEFS[TREBLE]),
        (0, change, CLEFS[ALTO]),
        (1, start, CLEFS[BASS]),
    ]
    sharps = "0:1,3:1"
    assert engraved.changes("KeySignature") == [(0, change, sharps), (1, change, sharps)]
    assert engraved.items("TimeSignature") == [
        (staff, time, metre)
        for staff in (0, 1)
        for time, metre in ((start, "4/4"), (change, "3/4"))
    ]


def lines_score():
    """Return lines that cross barlines and voice changes, tuplets, and lengths that need ties."""
    quarter, eighth, half = Fraction(1, 4), Fraction(1, 8), Fraction(1, 2)
    outer = _tuplet(1, 3, 2, quarter)
    inner = _tuplet(2, 3, 2, eighth, nested_in=1)
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(_group(half, "G4", slur_start=True), _group(half, _note("C5", tie_forward=True))),
        [  # One voice becomes two under a slur, a tie and a hairpin.
            _voice(
                _group(quarter, "C5"),
                _group(quarter, "D5", slur_end=True),
                _group(half, _note("E5", tie_forward=True), "G5"),
            ),
            _voice(
                _group(half, "A4"),
                _group(half, _note("F4", tie_forward=True), slur_start=True),
                index=1,
            ),
        ],
        [
            _voice(_group(half, "E5", "B5"), _rest(half)),
            _voice(_group(half, "F4"), _group(half, "D4", slur_end=True), index=1),
        ],
        _voice(  # A triplet within a triplet, then lengths that need tied heads.
            _group(Fraction(1, 6), "C5", **outer),
            _group(Fraction(1, 18), "D5", **inner),
            _group(Fraction(1, 18), "E5", **inner),
            _rest(Fraction(1, 18), **inner),
            _group(Fraction(1, 6), "F5", **outer),
            _group(Fraction(5, 16), "G5"),
            _rest(Fraction(3, 16)),
        ),
        _voice(  # This glissando passes a rest and a chord to reach one chord note.
            _group(Fraction(5, 8), _note("A4", articulation=GLISSANDO_START)),
            _rest(eighth),
            _group(eighth, "C4", "E4"),
            _group(eighth, "G4", _note("C5", articulation=GLISSANDO_END)),
        ),
        _voice(  # This one joins the upper note of a chord to the lower of the next.
            _group(half, _note("C4", dynamic=3), _note("G4", articulation=GLISSANDO_START)),
            _group(half, _note("E5", articulation=GLISSANDO_END, dynamic=5), "B5"),
        ),
        _voice(
            _group(eighth, "C5"),
            _group(eighth, "D5"),
            _rest(eighth),
            _group(eighth, "E5"),
            *(_group(Fraction(1, 12), name) for name in ("F5", "G5", "A5")),
            _rest(quarter, visible=False),
            beams=[range(4)],
        ),
        _voice(_group(Fraction(1, 257), "C5"), _group(Fraction(256, 257), "D5")),
        _voice(_group(2, "E5")),
        hairpins=[
            {"start": _time(1, half), "end": _time(3, half), "type": 0, "target": 6},
            {"start": _time(5), "end": _time(6), "type": 1, "target": 3},
            {"start": _time(6), "end": _time(6, half), "type": 0, "target": 7},
            {"start": _time(9, 1), "end": _time(10), "type": 1},
        ],
    )
    return [violin], {"time_map": [_metre(1, [1] * 4, 4), _metre(9, [1] * 8, 4)]}


def test_bars_of_their_own_length_engrave_without_bar_check_warnings(engraver):
    """A pickup, a split bar, an overfull bar and a change of metre after it."""
    quarter = Fraction(1, 4)
    lengths = [quarter, 1, Fraction(3, 4), quarter, Fraction(5, 4), Fraction(3, 4)]
    starts = [sum(lengths[:bar], Fraction(0)) for bar in range(len(lengths))]

    def bar(number, name, grace=False):
        notes = [_group(quarter, name) for _ in range(int(lengths[number - 1] / quarter))]
        if grace:  # The grace takes half of the first quarter's time.
            eighth = Fraction(1, 8)
            notes[:1] = [_grace(eighth, ACCIACCATURA, "B4"), _group(eighth, name)]
        return _voice(*notes)

    violin = _part("Violin", VIOLIN, *(bar(n, "C5", grace=n == 6) for n in range(1, 7)))
    cello = _part("Cello", CELLO, *(bar(n, "C3") for n in range(1, 7)))
    bar_map = [
        {"bar": 1, "label": "0", "duration": _beat(quarter), "upbeat": True},
        {"bar": 3, "duration": _beat(Fraction(3, 4))},
        {"bar": 4, "label": "X1", "duration": _beat(quarter), "upbeat": True},
        {"bar": 5, "duration": _beat(Fraction(5, 4))},
    ]
    # Engraving fails on any warning, a failed bar check included.
    _, engraved = engraver.engrave(
        [violin, cello],
        time_map=[_metre(1, [1] * 4, 4), _metre(6, [1] * 3, 4)],
        key_map=[{"position": _time(1), "key": C_MAJOR}],
        bar_map=bar_map,
    )
    end = starts[-1] + lengths[-1]
    onsets = [quarter * index for index in range(int(end / quarter))]
    for staff in (0, 1):
        heads = [
            row["start"]
            for row in engraved.rows["NoteHead"]
            if row["staff"] == staff and not row["start"][1]
        ]
        expected = [
            starts[-1] + Fraction(1, 8) if staff == 0 and at == starts[-1] else at for at in onsets
        ]
        assert sorted(start[0] for start in heads) == expected
    assert engraved.items("TimeSignature") == [
        (staff, engraved_time, metre)
        for staff in (0, 1)
        for engraved_time, metre in (
            ((Fraction(0), Fraction(0)), "4/4"),
            ((starts[-1], Fraction(-1, 8)), "3/4"),
        )
    ]


def test_lines_and_rhythms_survive_barlines_and_voice_changes(engraver):
    """Ties, slurs, glissandi, hairpins and tuplets keep both stored ends."""
    eighth, half = Fraction(1, 8), Fraction(1, 2)
    parts, changes = lines_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    assert len(expected.ties()) == 3 and len(expected.slurs()) == 2
    # Each twelfth without a stored context implies a ratio of its own.
    twelfths = [6 + half + Fraction(index, 12) for index in range(3)]
    implied = [(0, onset, onset, "3/2") for onset in twelfths]
    assert [
        (staff, start[0], end[0], ratio)
        for staff, start, end, ratio in engraved.spanners("TupletBracket")
    ] == sorted([*expected.tuplets(), *implied])
    rests = defaultdict(Fraction)
    for row in engraved.rows["Rest"]:
        rests[row["start"][0]] += Fraction(row["details"].split()[0])
    # 3/16 is one dotted eighth; every printed rest has a single value here.
    assert dict(rests) == {
        event["time"]: _fraction(event["duration"])
        for event in expected.events
        if event["type"] == "rest" and event["visible"]
    }
    assert engraved.spanners("Hairpin") == [
        (0, (half, 0), (2 + half, 0), "1"),
        (0, (Fraction(4), 0), (Fraction(5), 0), "-1"),
        (0, (Fraction(5), 0), (5 + half, 0), "1"),
        (0, (Fraction(9), 0), (Fraction(10), 0), "-1"),
    ]
    # A target the note already states prints once; a different one stays as text.
    assert engraved.items("DynamicText") == [
        (0, (2 + half, 0), "f"),
        (0, (Fraction(5), 0), "p"),
        (0, (5 + half, 0), "mf"),
    ]
    assert engraved.items("TextScript") == [(0, (5 + half, 0), "ff")]
    stored_beam = (0, (Fraction(6), 0), (6 + 3 * eighth, 0), "")
    assert stored_beam in engraved.spanners("Beam")


def _mark_bars():
    """Return every per-note mark on single notes, then on one note of a chord."""
    quarter = Fraction(1, 4)
    single = [
        _group(quarter, _note("C5", articulation=mark))
        for mark, disposition in enumerate(ARTICULATIONS)
        if disposition
    ]
    single += [
        _group(quarter, _note("D5", ornament=_ornament(kind, interval=2 if kind == 0 else 0)))
        for kind in range(ARPEGGIO)
    ]
    single += [_group(quarter, _note("E5", dynamic=level)) for level in range(len(DYNAMICS))]
    single += [_group(quarter, _note("F5", notation_head=head)) for head in range(8)]
    technical = [
        _technical(0, fingering=[2, 3]),
        _technical(1, number=4),
        _technical(1, number=12),
        _technical(2, number=5),
        _technical(3, pattern="down up up"),
        _technical(4),
        *(_technical(5, slide_direction=direction) for direction in range(4)),
        _technical(6),
        _technical(7),
        _technical(8, bend_cents=150),
        _technical(8, bend_cents=-100),
        *(_technical(9, vibrato_speed=speed) for speed in range(4)),
        _technical(10),
    ]
    single += [_group(quarter, _note("G5", technical=[mark])) for mark in technical]
    chords = [
        _group(quarter, "C4", _note("E4", articulation=mark))
        for mark, disposition in enumerate(ARTICULATIONS)
        if disposition
    ]
    chords += [
        _group(quarter, "D4", _note("F4", ornament=_ornament(kind))) for kind in range(ARPEGGIO)
    ]
    chords += [_group(quarter, "E4", _note("G4", notation_head=head)) for head in range(8)]
    chords += [
        _group(quarter, _note("F4", technical=[mark]), "A4")
        for mark in technical
        if mark["type"] not in (4, 10)
    ]
    return single, chords


def marks_score():
    """Return every per-note mark, and marks that compete for one place."""
    single, chords = _mark_bars()
    combined = [  # Marks that compete for one place at one onset.
        _group(
            Fraction(1, 4),
            _note("C4", dynamic=6, articulation=6, tie_forward=True),
            _note("E4", dynamic=3, articulation=4, technical=[_technical(0, fingering=[1])]),
            slur_start=True,
        ),
        _group(Fraction(1, 4), "C4", slur_end=True),
        *(
            _group(
                Fraction(1, 4),
                *(_note(name, dynamic=5, ornament=_ornament(ARPEGGIO, way)) for name in names),
                slur_start=way == 0,
                slur_end=way == 1,
            )
            for way, names in enumerate((("C4", "E4", "G4"), ("D4", "F4"), ("E4", "G4")))
        ),
    ]
    for group in combined:  # The stored document omits false endpoints.
        for field in ("slur_start", "slur_end"):
            if not group.get(field, True):
                del group[field]
    groups = [*single, *chords, *combined]
    while len(groups) % 4:
        groups.append(_rest(Fraction(1, 4)))
    bars = [_voice(*groups[start : start + 4]) for start in range(0, len(groups), 4)]
    return [_part("Violin", VIOLIN, *bars)], {}


def test_every_note_mark_reaches_its_note_or_column(engraver):
    """Scripts, digits, dynamics, texts and heads belong to the stored note, singly or in chords."""
    parts, changes = marks_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    _check_marks(expected, engraved)
    first = Fraction(sum(map(len, _mark_bars())) + 2, 4)
    assert engraved.items("Arpeggio") == [
        (0, (first + index * Fraction(1, 4), 0), direction)
        for index, direction in enumerate(("1", "-1", "0"))
    ]


def _key(tonic, accidental, accidentals, intervals, name="", description=""):
    result = {
        "root": {"letter": LETTERS.index(tonic), "accidental": accidental, "octave": 4},
        "accidentals": accidentals,
        "mode_intervals": intervals,
        "mode_note_count": len(intervals),
    }
    if name:
        result.update(mode_name=name, mode_description=description)
    return result


def _tempo(position, rate, unit, transition=0, **fields):
    rate = Fraction(rate)
    return {
        "position": position,
        "bpm_num": rate.numerator,
        "bpm_den": rate.denominator,
        "beat_unit": unit,
        "transition": transition,
        "linear_duration": _beat(0),
        "old_unit": 3,
        "new_unit": 3,
        **fields,
    }


def staves_score():
    """Return every staff state, Score mark and span on three Parts."""
    quarter, half = Fraction(1, 4), Fraction(1, 2)
    allegro = _direction("tempo_text", text="Allegro")
    piano = _part(
        "Piano",
        PIANO,
        [
            _voice(
                allegro,
                _group(half, "C5"),
                _direction("clef", new_clef=TENOR),
                _direction("ottava_start", ottava_shift=12),
                _group(half, "D5"),
            ),
            _voice(
                _direction("pedal_down"),
                _group(half, "C3"),
                _direction("clef", new_clef=TREBLE),
                _group(half, "E4"),
                index=1,
                staff=1,
            ),
        ],
        [
            _voice(_group(Fraction(3, 4), _note("G5", tie_forward=True))),
            # The lower voice crosses to the upper staff under its slur.
            _voice(_group(Fraction(3, 4), "F3", slur_start=True), index=1, staff=1),
        ],
        [
            _voice(_group(Fraction(5, 8), "G5")),
            _voice(
                _direction("clef", new_clef=ALTO),
                _direction("ottava_start", ottava_shift=-24),
                _group(Fraction(3, 8), "A2"),
                _direction("ottava_end"),
                _group(quarter, "B2"),
                index=1,
                staff=1,
            ),
        ],
        [
            _voice(
                _direction("ottava_end"),
                _direction("repeat_end"),
                _direction("repeat_start"),
                _direction("segno"),
                _direction("pedal_up"),
                _group(half, "E5"),
                _direction("double_bar"),
                _direction("breath"),
                _group(half, "C5"),
            ),
            _voice(_group(1, "C4", slur_end=True), index=1, staff=0),
        ],
        [
            _voice(
                _direction("coda"),
                _direction("text", text='say "\\\\hush"'),
                _direction("caesura"),
                _group(half, "C5"),
                _direction("final_bar"),
                _group(half, "D5"),
            ),
            _voice(_rest(1), index=1, staff=1),
        ],
        definition={"staff_count": 2, "staff_clefs": [TREBLE, BASS]},
        part_directives=[
            {"start": _time(2), "end": _time(3), "directive": 6, "divisi_count": 2},
            {"start": _time(5), "end": _time(6), "directive": 14},
        ],
    )
    chord = {
        "type": "chord_symbol",
        "root": {"letter": 6, "accidental": -1, "octave": 4},
        "quality": "maj7",
        "bass": {"letter": 1, "accidental": 0, "octave": 4},
    }
    clarinet = _part(
        "Clarinet",
        CLARINET,
        _voice(allegro, _group(1, "Bb4")),
        _voice(chord, _group(Fraction(3, 4), "Eb4")),
        _voice(_group(Fraction(5, 8), "F#4")),
        _voice(_group(half, "C4"), _direction("tempo_text", text="dolce"), _group(half, "D4")),
        _voice(_group(1, "E4")),
    )
    snare = _part(
        "Snare",
        SNARE_DRUM,
        *(_voice(_group(length, "D4")) for length in (1, Fraction(3, 4), Fraction(5, 8), 1)),
        _voice(_direction("clef", new_clef=TAB), _group(1, "D4")),
        definition={"clef": PERCUSSION},
    )
    dorian = _key("D", 0, 0, [0, 2, 3, 5, 7, 9, 10], "dorian", "Minor with raised 6th")
    keys = [
        (_time(1), _key("B", -1, -2, C_MAJOR["mode_intervals"], "major", "Ionian mode")),
        (_time(2), dorian),
        (_time(3), _key("E", 0, 1, [0, 1, 4, 5, 7, 8, 11])),
        (_time(4, half), D_MAJOR),
    ]
    return [piano, clarinet, snare], {
        "time_map": [
            _metre(1, [1] * 4, 4),
            _metre(2, [1] * 3, 4),
            _metre(3, [3, 2], 8),
            _metre(4, [2, 2], 4),
        ],
        "key_map": [{"position": position, "key": key} for position, key in keys],
        "tempo_map": [
            _tempo(_time(1), 120, 3),
            _tempo(_time(2), Fraction(185, 2), 4),
            _tempo(_time(4), 60, 3, 1, linear_duration=_beat(Fraction(11, 8))),
            _tempo(_time(4, half), 120, 3, 2, old_unit=5),
        ],
        "rehearsal_marks": [{"position": _time(2), "label": "A"}],
    }


def test_staves_keep_clefs_keys_metres_tempos_and_spans(engraver):
    """Staff state, Score marks and spans reach every staff they belong to at their exact time."""
    half = Fraction(1, 2)
    parts, changes = staves_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    bars = [(start, Fraction(0)) for start in expected.bar_starts[0]]
    middle = (bars[3][0] + half, 0)
    turn = (half, 0)
    assert engraved.changes("Clef") == [
        (0, bars[0], CLEFS[TREBLE]),
        (0, turn, CLEFS[TENOR]),
        (1, bars[0], CLEFS[BASS]),
        (1, turn, CLEFS[TREBLE]),
        (1, bars[2], CLEFS[ALTO]),
        (2, bars[0], CLEFS[TREBLE]),
        (3, bars[0], CLEFS[PERCUSSION]),
        (3, bars[4], CLEFS[TAB]),
    ]
    order = "FCGDAEB"

    def signature(fifths):
        steps = order[:fifths] if fifths >= 0 else order[::-1][:-fifths]
        sign = 1 if fifths > 0 else -1
        return ",".join(sorted(f"{LETTERS.index(step)}:{sign}" for step in steps))

    concert = [(bars[0], -2), (bars[1], 0), (bars[2], 1), (middle, 2)]
    assert engraved.changes("KeySignature") == [
        (staff, time, signature(fifths + (2 if staff == 2 else 0)))
        for staff in range(4)
        for time, fifths in concert
        if (staff, fifths) != (2, -2)  # No signature is printed for written C major.
    ]
    assert engraved.items("TimeSignature") == [
        (staff, bars[bar], metre)
        for staff in range(4)
        for bar, metre in enumerate(("4/4", "3/4", "5/8", "4/4"))
    ]
    special = {(time, glyph) for _, time, glyph in engraved.items("BarLine") if glyph != "|"}
    assert special == {(bars[3], ":|.|:"), (middle, "||"), ((bars[4][0] + half, 0), "|.")}
    # One mark holds each time's rate and words, in whole notes per beat unit.
    assert [(time, text) for _, time, text in engraved.marks("MetronomeMark")] == [
        (bars[0], "1/4 120 Allegro"),
        (bars[1], "3/8 185/2 "),
        (bars[3], "1/4 60 "),
        (middle, "1/4 120 dolce metric modulation 8 = 4"),
    ]
    assert [(time, text) for _, time, text in engraved.marks("RehearsalMark")] == [(bars[1], "[A]")]
    # A bracket ends on the last head it covers, here the second tied head of 5/8.
    assert engraved.spanners("OttavaBracket") == [
        (0, turn, (bars[2][0] + half, 0), "8"),
        (1, bars[2], bars[2], "15"),
    ]
    assert engraved.items("SustainPedal") == [(1, bars[0], "Ped."), (1, bars[3], "*")]
    assert engraved.items("BreathingSign") == [
        (0, middle, "breathing-event"),
        (0, bars[4], "caesura-event"),
    ]
    assert engraved.items("TextScript") == sorted(
        [
            (0, bars[1], "divisi a 2"),
            (0, bars[1], "linear tempo transition"),
            (0, bars[2], "end divisi a 2"),
            (0, bars[4], "una corda"),
            (0, bars[4], 'say "\\\\hush"'),
            (0, bars[5], "end una corda"),
            (2, bars[1], "Cmaj7/E"),
        ]
    )
    assert [(staff, time, text.split()[0]) for staff, time, text in engraved.items("Script")] == [
        (0, bars[3], "segno"),
        (0, bars[4], "coda"),
    ]
    assert [row[:2] for row in engraved.items("MultiMeasureRest")] == [(1, bars[4])]


def local_metres_score():
    """Return two Parts whose bars differ in length."""
    half = Fraction(1, 2)
    violin = _part("Violin", VIOLIN, *(_voice(_group(Fraction(3, 4), n)) for n in ("C5", "D5")))
    cello = _part("Cello", CELLO, *(_voice(_group(half, name)) for name in ("C3", "D3")))
    for measure in cello["measures"]:
        measure["local_time"] = {"groups": [1, 1], "denominator": 4}
    cello["measures"][1]["local_key"] = D_MAJOR
    return [violin, cello], {"time_map": [_metre(1, [1] * 3, 4)]}


def test_measure_local_metres_keep_their_own_barlines(engraver):
    """Each staff keeps the metre and barlines of its own bars."""
    half = Fraction(1, 2)
    parts, changes = local_metres_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    for staff, starts in enumerate(expected.bar_starts):
        found = {time[0] for owner, time, _ in engraved.items("BarLine") if owner == staff}
        assert found == set(starts[1:])
    zero = (Fraction(0), 0)
    assert engraved.items("TimeSignature") == [(0, zero, "3/4"), (1, zero, "2/4")]
    assert engraved.changes("KeySignature") == [(1, (half, 0), "0:1,3:1")]


def end_marks_score(barline):
    """Return an ottava, a pedal and a barline that all stand at the Score end.

    The pedal is released in the upper staff and pressed in the lower. The
    violin has no marks; the barline is the whole Score's.
    """
    quarter, half = Fraction(1, 4), Fraction(1, 2)
    piano = _part(
        "Piano",
        PIANO,
        [
            _voice(_group(1, "C5")),
            _voice(
                _group(half, "C3"), _direction("pedal_down"), _group(half, "D3"), index=1, staff=1
            ),
        ],
        [
            _voice(
                _direction("ottava_start", ottava_shift=12),
                _group(half, "D5"),
                _group(quarter, "E5"),
                _direction("ottava_end"),
                _direction(barline),
                _direction("pedal_up"),
            ),
            _voice(_group(Fraction(3, 4), "E3"), index=1, staff=1),
        ],
        definition={"staff_count": 2, "staff_clefs": [TREBLE, BASS]},
    )
    violin = _part("Violin", VIOLIN, _voice(_group(1, "G4")), _voice(_group(Fraction(3, 4), "A4")))
    return [piano, violin], {"time_map": [_metre(1, [1] * 4, 4), _metre(2, [1] * 3, 4)]}


@pytest.mark.parametrize(
    ("barline", "glyph"), [("final_bar", "|."), ("repeat_end", ":|."), ("double_bar", "||")]
)
def test_marks_at_the_score_end_are_engraved_there(engraver, barline, glyph):
    """The last barline, the pedal release and the end of an ottava close the last bar."""
    parts, changes = end_marks_score(barline)
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    end = (Fraction(7, 4), 0)
    assert end[0] == expected.bar_starts[0][-1]
    assert [row for row in engraved.items("BarLine") if row[1] == end] == [
        (staff, end, glyph) for staff in range(3)
    ]
    assert engraved.items("SustainPedal") == [
        (1, (Fraction(1, 2), 0), "Ped."),
        (1, end, "*"),
    ]
    # A bracket ends on the last head it covers.
    assert engraved.spanners("OttavaBracket") == [(0, (Fraction(1), 0), (Fraction(3, 2), 0), "8")]


def test_marks_at_the_end_of_local_metres_close_their_own_staff(engraver):
    """A Part whose last bar has its own length ends at that length."""
    parts, changes = local_metres_score()
    for part, barline in zip(parts, ("final_bar", "repeat_end"), strict=True):
        voice = part["measures"][-1]["voices"][0]
        length = voice["events"][-1]["duration"]
        voice["events"].insert(0, {**_direction("pedal_down"), "offset": _beat(0)})
        for mark in (barline, "pedal_up"):
            voice["events"].append({**_direction(mark), "offset": length})
    score, engraved = engraver.engrave(parts, **changes)
    ends = [starts[-1] for starts in Expected(score).bar_starts]
    assert ends == [Fraction(3, 2), Fraction(1)]
    closing = [row for row in engraved.items("BarLine") if row[2] != "|"]
    assert closing == [(0, (ends[0], 0), "|."), (1, (ends[1], 0), ":|.")]
    releases = [row for row in engraved.items("SustainPedal") if row[2] == "*"]
    assert releases == [(0, (ends[0], 0), "*"), (1, (ends[1], 0), "*")]


def part_ends_score(target, unit=1):
    """Return one bar in which every kind of Part span ends at the Score end.

    The bar is unit long. The piano also closes an ottava, a pedal and a repeat
    there; the violin has a hairpin without a target.
    """
    half = Fraction(unit) / 2
    whole = {"start": _time(1), "end": _time(2)}
    piano = _part(
        "Piano",
        PIANO,
        [
            _voice(
                _direction("ottava_start", ottava_shift=12),
                _group(half, "D5"),
                _group(half, "E5"),
                _direction("ottava_end"),
                _direction("repeat_end"),
                _direction("final_bar"),
                _direction("pedal_up"),
            ),
            _voice(_direction("pedal_down"), _group(half * 2, "E3"), index=1, staff=1),
        ],
        definition={"staff_count": 2, "staff_clefs": [TREBLE, BASS]},
        hairpins=[{"start": _time(1, half), "end": _time(2), "type": 0, "target": target}],
        part_directives=[
            {**whole, "directive": 14},
            {**whole, "directive": 6, "divisi_count": 2},
        ],
    )
    violin = _part(
        "Violin",
        VIOLIN,
        _voice(_group(half * 2, "G4")),
        hairpins=[{**whole, "type": 1}],
        part_directives=[{**whole, "directive": 6, "divisi_count": 3}],
    )
    beat = Fraction(unit) / 4
    return [piano, violin], {"time_map": [_metre(1, [beat.numerator] * 4, beat.denominator)]}


@pytest.mark.parametrize("target", range(len(DYNAMICS)), ids=DYNAMICS)
def test_targets_and_directives_are_drawn_at_the_score_end(engraver, target):
    """What closes a Part span at the Score end is on the page with every other mark there."""
    unit = Fraction(1, 8) if target % 2 else Fraction(1)
    parts, changes = part_ends_score(target, unit)
    score, engraved = engraver.engrave(parts, **changes)
    _check_notes(Expected(score), engraved)
    start, end = (Fraction(0), 0), (unit, 0)
    assert engraved.items("DynamicText") == [(0, end, DYNAMICS[target])]
    assert engraved.spanners("Hairpin") == [
        (0, (unit / 2, 0), end, "1"),
        (2, start, end, "-1"),
    ]
    assert engraved.items("TextScript") == sorted(
        [
            (0, start, "una corda"),
            (0, start, "divisi a 2"),
            (0, end, "end una corda"),
            (0, end, "end divisi a 2"),
            (2, start, "divisi a 3"),
            (2, end, "end divisi a 3"),
        ]
    )
    assert engraved.items("SustainPedal") == [(1, start, "Ped."), (1, end, "*")]
    assert engraved.spanners("OttavaBracket") == [(0, start, (unit / 2, 0), "8")]
    assert engraved.items("BarLine") == [(staff, end, ":|.") for staff in range(3)]


def test_part_spans_end_with_their_own_staff_in_local_metres(engraver):
    """The shorter Part's targets and directives stand at its own last barline."""
    parts, changes = local_metres_score()
    for part, target in zip(parts, (6, 3), strict=True):
        whole = {"start": _time(1), "end": _time(3)}
        part["fields"]["hairpins"] = [{**whole, "type": 0, "target": target}]
        part["fields"]["part_directives"] = [{**whole, "directive": 14}]
    score, engraved = engraver.engrave(parts, **changes)
    ends = [(starts[-1], 0) for starts in Expected(score).bar_starts]
    assert engraved.items("DynamicText") == [(0, ends[0], "f"), (1, ends[1], "p")]
    texts = [row for row in engraved.items("TextScript") if row[2].startswith("end")]
    assert texts == [(staff, end, "end una corda") for staff, end in enumerate(ends)]


@pytest.mark.parametrize(
    ("barlines", "glyph", "signs"),
    [
        (["double_bar"], "||", ["breath"]),
        (["final_bar", "double_bar"], "|.", ["caesura"]),
        (["repeat_end", "final_bar"], ":|.", ["breath", "caesura"]),
        (["repeat_start"], ".|:", ["breath"]),
        (["repeat_start", "repeat_end"], ":|.|:", ["caesura"]),
    ],
)
@pytest.mark.parametrize("local", [False, True])
def test_marks_before_the_first_note_are_drawn(engraver, barlines, glyph, signs, local):
    """Breathing signs and closing barlines are visible where no line of music ends."""
    marks = map(_direction, [*barlines, *signs])
    grace = _grace(Fraction(1, 16), ACCIACCATURA, "A4")
    violin = _part("Violin", VIOLIN, _voice(*marks, grace, _group(Fraction(11, 16), "C5")))
    if local:
        cello = _part(
            "Cello", CELLO, _voice(_direction("repeat_start"), _group(Fraction(3, 8), "C3"))
        )
        cello["measures"][0]["local_time"] = {"groups": [1] * 3, "denominator": 8}
    else:
        cello = _part("Cello", CELLO, _voice(_group(2 * Fraction(3, 8), "C3")))
    score, engraved = engraver.engrave([violin, cello], time_map=[_metre(1, [1] * 3, 4)])
    start = Expected(score).state_moment(Fraction(0))
    glyphs = (glyph, ".|:" if local else glyph)  # Bars of their own length have their own.
    first = [row for row in engraved.items("BarLine") if row[1] == start]
    assert first == [(staff, start, drawn) for staff, drawn in enumerate(glyphs)]
    events = {"breath": "breathing-event", "caesura": "caesura-event"}
    assert engraved.items("BreathingSign") == [(0, start, events[sign]) for sign in signs]


def _lyric(text, verse=1, syllabic=0, extend=False):
    return {"text": text, "verse": verse, "syllabic": syllabic, "extend": extend}


def lyrics_score():
    """Return two verses with words, melismas, a grace and a tie."""
    quarter, half = Fraction(1, 4), Fraction(1, 2)
    single, begin, middle, end = range(4)
    soprano = _part(
        "Soprano",
        SOPRANO,
        _voice(
            _group(
                quarter,
                _note("C5", lyrics=[_lyric("Al", syllabic=begin), _lyric("One", 2, single)]),
            ),
            _grace(Fraction(1, 16), ACCIACCATURA, "E5"),
            _group(Fraction(3, 16), _note("D5", lyrics=[_lyric("le", syllabic=middle)])),
            _group(half, _note("E5", tie_forward=True)),
        ),
        _voice(
            _group(quarter, "E5"),
            _group(
                quarter,
                _note("F5", lyrics=[_lyric("lu", syllabic=end, extend=True), _lyric("two", 2)]),
            ),
            _group(Fraction(5, 16), "G5"),
            _rest(Fraction(3, 16)),
        ),
        _voice(
            _group(half, _note("E5", lyrics=[_lyric('"ah"', 2, extend=True)])),
            _group(half, "D5"),
        ),
    )
    return [soprano], {}


def test_lyrics_align_every_verse_hyphen_and_extender(engraver):
    """Each verse keeps its syllables on their notes, across skips, graces and melismas."""
    begin, middle = 1, 2
    parts, changes = lyrics_score()
    score, engraved = engraver.engrave(parts, **changes)
    expected = Expected(score)
    _check_notes(expected, engraved)
    syllables, hyphens, extenders = [], [], []
    for lane, verse in enumerate((1, 2)):
        word = melisma = None  # Where an unfinished word or extended syllable stands.
        reached = Fraction(0)
        for event in expected.groups():
            if expected.is_grace(event):
                continue
            for lyric in event["notes"][0].get("lyrics", ()):
                if lyric["verse"] != verse:
                    continue
                if word is not None:
                    hyphens.append((lane, word, event["time"], ""))
                if melisma is not None:
                    extenders.append((lane, melisma, reached, ""))
                syllables.append((lane, event["time"], event["time"], lyric["text"]))
                word = event["time"] if lyric["syllabic"] in (begin, middle) else None
                melisma = event["time"] if lyric["extend"] else None
            reached = event["time"]
        if melisma is not None:
            extenders.append((lane, melisma, reached, ""))

    def lanes(name):
        return sorted(
            (int(row["lane"]), row["start"][0], row["end"][0], row["details"])
            for row in engraved.rows[name]
        )

    assert (len(syllables), len(hyphens), len(extenders)) == (6, 2, 2)
    assert lanes("LyricText") == syllables
    assert lanes("LyricHyphen") == hyphens
    assert lanes("LyricExtender") == extenders
    assert lanes("StanzaNumber") == [(0, 0, 0, "1."), (1, 0, 0, "2.")]
