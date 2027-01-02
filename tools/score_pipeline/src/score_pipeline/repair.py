"""Repair stage for one page of engine MusicXML (Sunny's own code, MIT).

It changes only what a stated musical constraint forces, lists every change, and never adds a pitched note.
It does not make staves agree on a key: transposing instruments legitimately differ (see check.py, which flags it).
Each output bar gets one state: consistent (as read), repaired (changes listed) or doubtful (reason).
None of the three states says that a bar is correct."""

import itertools
import re
from collections import Counter
from fractions import Fraction as F

from lxml import etree

# ---------------------------------------------------------------- settings
CFG = dict(
    x_tolerance=22,  # image pixels within which notes on two staves are taken as simultaneous
    max_cost=2,  # most rhythm edits in one voice of one bar
    spacing_slack=0.85,  # a longer note may take this share of a shorter note's space before it counts against a reading
    use_spacing=True,  # horizontal spacing breaks ties between rhythm repairs
    joint_limit=4000,  # most combinations of per-voice repairs compared in one bar
    enforce_accidentals=True,  # an accidental holds for the rest of its bar
    realign=True,  # where staves disagree on the number of bars, cut them again by horizontal position
)
DIV = 10080
# what a bar's changes and doubts say when the lines or bar lines of its page were put together anew here: the
# number of bars around it is then this stage's reconstruction, not the reading (see joining.py)
REBUILT = (
    "falsely split staff",
    "cut again from its horizontal position",
    "staves disagree on the number of bars",
    "different numbers of systems",
    "bar of double length",
    "(false bar line)",
)
STEPS = "CDEFGAB"
MIDDLE = {
    ("G", "2"): 4 * 7 + 6,
    ("F", "4"): 3 * 7 + 1,
    ("C", "3"): 4 * 7 + 0,
    ("C", "4"): 3 * 7 + 5,
    ("G", "1"): 5 * 7 + 1,
    ("F", "3"): 3 * 7 + 3,
    ("C", "1"): 4 * 7 + 4,
    ("C", "2"): 4 * 7 + 2,
}
TYPE_NAMES = {
    F(16): "long",
    F(8): "breve",
    F(4): "whole",
    F(2): "half",
    F(1): "quarter",
    F(1, 2): "eighth",
    F(1, 4): "16th",
    F(1, 8): "32nd",
    F(1, 16): "64th",
    F(1, 32): "128th",
}


def shape(d):
    """(base, dots, tuplet) for a duration in quarters, or None."""
    for base in TYPE_NAMES:
        for tup in (F(1), F(2, 3), F(4, 5), F(4, 7), F(8, 9)):
            for dots, mult in ((0, F(1)), (1, F(3, 2)), (2, F(7, 4))):
                if base * mult * tup == d and (tup == 1 or dots < 2):
                    return base, dots, tup
    return None


class Event:
    def __init__(self, onset, dur, notes, pre):
        self.onset, self.dur, self.notes, self.pre = onset, dur, notes, pre
        self.grace = notes[0].find("grace") is not None
        self.rest = notes[0].find("rest") is not None
        self.x = None
        for n in notes:
            for c in n:
                if c.tag is etree.Comment:
                    m = re.search(r"imgpos:\s*(-?\d+)", c.text or "")
                    if m:
                        self.x = int(m.group(1)) if self.x is None else min(self.x, int(m.group(1)))


class Bar:
    """One measure of one part, parsed into voices.

    Nothing is left out. `head` holds what opens the bar (print, attributes, a left barline) and `tail`
    its closing barline. Any other element that is not a note goes with the note written straight
    after it (`Event.pre`, as (time, element)); with no such note it keeps its time (`marks`, as
    (time, element), the time None for the end of the bar).
    """

    def __init__(self, m, div):
        self.number = m.get("number")
        self.attrib = dict(m.attrib)
        self.head, self.tail, self.voices, self.marks = [], [], {}, []
        self.div = div
        self.source = list(m)
        pos, end, last, pending, seen = F(0), F(0), None, [], False
        for ch in self.source:
            if ch.tag == "attributes" and ch.findtext("divisions"):
                div = self.div = int(float(ch.findtext("divisions")))
            in_divisions(ch, div)
            if ch.tag == "note":
                seen = True
                key = (ch.findtext("staff") or "1", ch.findtext("voice") or "1")
                dur = F(int(float(ch.findtext("duration") or 0)), DIV)
                if ch.find("chord") is not None and last is not None:
                    last.notes.append(ch)
                    last.pre += pending
                    pending = []
                    continue
                last = Event(pos, dur, [ch], pending)
                pending = []
                self.voices.setdefault(key, []).append(last)
                pos += dur
                end = max(end, pos)
            elif ch.tag in ("backup", "forward"):
                self.marks += pending
                pending = []
                step = F(int(float(ch.findtext("duration"))), DIV)
                pos += step if ch.tag == "forward" else -step
                end = max(end, pos)
            elif ch.tag == "barline" and ch.get("location") != "middle":
                (self.head if ch.get("location") == "left" else self.tail).append(ch)
            elif ch.tag in ("print", "attributes") and not seen:
                self.head.append(ch)
            else:
                pending.append((pos, ch))
        self.marks = [(None if t == end else t, el) for t, el in self.marks + pending]
        self.changes, self.doubts = [], []
        self.read = self.layout()

    @classmethod
    def made(cls, number, div, changes=(), doubts=()):
        """A bar that the repair puts together itself."""
        b = cls.__new__(cls)
        b.number, b.div, b.attrib, b.source, b.read = number, div, {}, None, None
        b.head, b.tail, b.voices, b.marks = [], [], {}, []
        b.changes, b.doubts = list(changes), list(doubts)
        return b

    def layout(self):
        """What decides whether the bar can be written back element by element."""
        return (
            tuple(map(id, self.head + self.tail)),
            tuple(
                (k, e.onset, e.dur, tuple(map(id, e.notes)))
                for k, evs in sorted(self.voices.items())
                for e in evs
            ),
        )

    def new_system(self):
        return any(h.tag == "print" and h.get("new-system") == "yes" for h in self.head)

    def length(self, key):
        evs = self.voices[key]
        return max((e.onset + e.dur for e in evs), default=F(0))


def in_divisions(element, div):
    """Restate every length inside an element of a bar in DIV parts of a quarter note."""
    if not isinstance(element.tag, str):
        return
    for d in element.iter("divisions"):
        d.text = str(DIV)
    if div == DIV:
        return
    for d in element.iter("duration", "offset"):
        d.text = str(round(float(d.text) * DIV / div))


def named(element) -> str:
    if not isinstance(element.tag, str):
        return "a comment"
    inside = element.find("direction-type/*")
    if element.tag == "attributes":
        inside = element[0] if len(element) else None
    return element.tag + ("" if inside is None else " (%s)" % inside.tag)


# ---------------------------------------------------------------- staff structure
def unfold_split_staff(bars, clefs, report):
    """A part read with two staves where the second is filled in only a minority of systems is one staff whose
    consecutive printed lines were taken for a system of two: write the second line's bars after the first's."""
    systems = []
    for b in bars:
        if not systems or b.new_system():
            systems.append([])
        systems[-1].append(b)
    used = [any(k[0] == "2" for b in s for k in b.voices) for s in systems]
    if not any(used) or sum(used) * 2 >= len(systems):
        return bars, False
    out = []
    for system, two in zip(systems, used):
        if not two:
            out.extend(system)
            continue
        second = []
        for b in system:
            c = Bar.made(
                b.number, b.div, ["second staff of a falsely split staff, written after the first"]
            )
            c.voices = {("1", k[1]): b.voices.pop(k) for k in list(b.voices) if k[0] == "2"}
            lower = [x for x in b.marks if x[1].findtext("staff") == "2"]
            b.marks = [x for x in b.marks if x not in lower]
            c.marks = lower
            for t, el in lower + [x for evs in c.voices.values() for e in evs for x in e.pre]:
                if el.tag != "attributes" and el.find("staff") is not None:
                    el.find("staff").text = "1"
            for evs in c.voices.values():
                for e in evs:
                    for x in [x for x in e.pre if x[1].find("clef") is not None]:
                        # its notes are moved to the first staff's clef below
                        e.pre.remove(x)
                        c.changes.append("could not keep a clef change of the second staff")
            shift = 0
            a, s = clefs.get("1"), clefs.get("2")
            if a in MIDDLE and s in MIDDLE:
                shift = MIDDLE[a] - MIDDLE[s]
            for evs in c.voices.values():
                for e in evs:
                    for n in e.notes:
                        if n.find("staff") is not None:
                            n.find("staff").text = "1"
                        if shift:
                            move(n, shift)
            b.changes.append("first staff of a falsely split staff")
            second.append(c)
        out.extend(system)
        out.extend(second)
    report["structure"].append(
        "unfolded a falsely split staff in %d of %d systems" % (sum(used), len(systems))
    )
    return out, True


def move(note, shift):
    p = note.find("pitch")
    if p is None:
        return
    d = int(p.findtext("octave")) * 7 + STEPS.index(p.findtext("step")) + shift
    p.find("step").text = STEPS[d % 7]
    p.find("octave").text = str(d // 7)


# ---------------------------------------------------------------- keys
def key_alter(fifths, step):
    order = "FCGDAEB"
    if fifths > 0 and step in order[:fifths]:
        return 1
    if fifths < 0 and step in order[::-1][:-fifths]:
        return -1
    return 0


def set_alter(note, alter):
    p = note.find("pitch")
    a = p.find("alter")
    if alter == 0:
        if a is not None:
            p.remove(a)
    else:
        if a is None:
            a = etree.Element("alter")
            p.find("step").addnext(a)
        a.text = str(alter)


def apply_key(bar, fifths):
    """Recompute the alterations of notes that carry no accidental of their own."""
    explicit = {}
    events = sorted((e for k, evs in bar.voices.items() for e in evs), key=lambda e: e.onset)
    for e in events:
        for n in e.notes:
            p = n.find("pitch")
            if p is None:
                continue
            at = (n.findtext("staff") or "1", p.findtext("step"), p.findtext("octave"))
            if any(t.get("type") == "stop" for t in n.findall("tie")):
                continue
            if n.find("accidental") is not None:
                explicit[at] = int(float(p.findtext("alter") or 0))
            else:
                set_alter(n, explicit.get(at, key_alter(fifths, p.findtext("step"))))


def enforce_accidentals(bar, fifths, report):
    """A note without its own accidental takes the last one of the same pitch earlier in the bar, else the key."""
    before = [
        (n, n.findtext("pitch/alter"))
        for k, evs in bar.voices.items()
        for e in evs
        for n in e.notes
        if n.find("pitch") is not None
    ]
    apply_key(bar, fifths)
    changed = sum((n.findtext("pitch/alter") or "0") != (a or "0") for n, a in before)
    if changed:
        bar.changes.append(
            "%d alterations made to follow the key and the accidentals in the bar" % changed
        )


def read_keys(bars):
    cur, out = 0, []
    for b in bars:
        for h in b.head:
            f = h.find("key/fifths") if h.tag == "attributes" else None
            if f is not None:
                cur = int(f.text)
        out.append(cur)
    return out


def system_index(bars):
    idx, s = [], 0
    for i, b in enumerate(bars):
        if i and b.new_system():
            s += 1
        idx.append(s)
    return idx


# ---------------------------------------------------------------- bar counts across parts
def equalise_bars(parts, nominal, report):
    """Parts of one system must have the same number of bars. A bar holding twice the measure is split; two bars
    that together hold at most one are joined; what is left unequal is flagged."""
    if len(parts) < 2:
        return
    systems = [system_index(b) for b in parts]
    n_sys = min(s[-1] for s in systems) + 1
    if len({s[-1] for s in systems}) > 1:
        for bars in parts:
            for b in bars:
                b.doubts.append("parts have different numbers of systems")
        return
    new = [[] for _ in parts]
    for s in range(n_sys):
        chunks = [
            [b for i, b in enumerate(bars) if systems[p][i] == s] for p, bars in enumerate(parts)
        ]
        counts = Counter(len(c) for c in chunks)
        best = max(counts.values())
        target = min(k for k, v in counts.items() if v == best)
        for p, chunk in enumerate(chunks):
            while len(chunk) < target:
                long = [
                    i
                    for i, b in enumerate(chunk)
                    if b.voices and max(b.length(k) for k in b.voices) == 2 * nominal
                ]
                if not long:
                    break
                i = long[0]
                chunk[i : i + 1] = split_bar(chunk[i], nominal)
                report["structure"].append("split a bar of double length (missed bar line)")
            while len(chunk) > target:
                pairs = [
                    i
                    for i in range(len(chunk) - 1)
                    if chunk[i].voices
                    and chunk[i + 1].voices
                    and not chunk[i + 1].head
                    and set(chunk[i].voices) == set(chunk[i + 1].voices)
                    and all(
                        chunk[i].length(k) + chunk[i + 1].length(k) == nominal
                        for k in chunk[i].voices
                    )
                ]
                if not pairs:
                    break
                i = pairs[0]
                join_bars(chunk[i], chunk[i + 1])
                del chunk[i + 1]
                report["structure"].append("joined two part bars (false bar line)")
            if len(chunk) != target:
                for c in chunks:
                    for b in c:
                        if "staves disagree on the number of bars in this system" not in b.doubts:
                            b.doubts.append("staves disagree on the number of bars in this system")
        for p, chunk in enumerate(chunks):
            new[p].extend(chunk)
    for p in range(len(parts)):
        parts[p][:] = new[p]


def extent(b):
    xs = [e.x for evs in b.voices.values() for e in evs if e.x is not None and not e.rest]
    return (min(xs), max(xs)) if xs else None


def realign_by_position(parts, report):
    """Where the staves of a system still disagree on its bars, take the bar lines of the staff whose bars are
    fullest as the common ones and cut every other staff's notes at those horizontal positions."""
    systems = [system_index(b) for b in parts]
    if len(parts) < 2 or len({s[-1] for s in systems}) > 1:
        return
    lengths = nominal_lengths(parts)
    new = [[] for _ in parts]
    done = 0
    for s in range(systems[0][-1] + 1):
        chunks = [
            [b for i, b in enumerate(bars) if systems[p][i] == s] for p, bars in enumerate(parts)
        ]
        if len({len(c) for c in chunks}) == 1:
            for p, c in enumerate(chunks):
                new[p].extend(c)
            continue
        counts = Counter(len(c) for c in chunks)

        def quality(c):
            full = sum(any(b.length(k) == lengths[0] for k in b.voices) for b in c)
            return (counts[len(c)], full / max(1, len(c)), len(c))

        ref = max(chunks, key=quality)
        spans = [extent(b) for b in ref]
        if (
            len(ref) < 1
            or any(x is None for x in spans)
            or any(a[1] >= b[0] for a, b in zip(spans, spans[1:]))
        ):
            for p, c in enumerate(chunks):
                new[p].extend(c)
            continue
        cuts = [(a[1] + 3 * b[0]) / 4 for a, b in zip(spans, spans[1:])]
        for p, chunk in enumerate(chunks):
            if chunk is ref:
                new[p].extend(chunk)
                continue
            new[p].extend(recut(chunk, cuts))
            done += 1
        for c in chunks:
            for b in c:
                if "staves disagree on the number of bars in this system" not in b.doubts:
                    b.doubts.append("staves disagree on the number of bars in this system")
        for b in new[0][-len(ref) :]:
            if "staves disagree on the number of bars in this system" not in b.doubts:
                b.doubts.append("staves disagree on the number of bars in this system")
    for p in range(len(parts)):
        parts[p][:] = new[p]
    if done:
        report["structure"].append("cut %d staff lines again at the common bar positions" % done)


def recut(chunk, cuts):
    out = [
        Bar.made(
            chunk[0].number, chunk[0].div, doubts=["bar cut again from its horizontal position"]
        )
        for _ in range(len(cuts) + 1)
    ]
    out[0].head, out[-1].tail = chunk[0].head, chunk[-1].tail
    where = 0
    for old in chunk:
        placed = []
        for k, evs in old.voices.items():
            for e in evs:
                if e.x is not None:
                    where_e = sum(e.x > c for c in cuts)
                    placed.append(where_e)
                else:
                    where_e = None
                e.target = where_e
        where = min(placed) if placed else where
        for k, evs in old.voices.items():
            last = where
            for e in evs:
                last = e.target if e.target is not None else last
                out[last].voices.setdefault(k, []).append(e)
    together = {}  # notes of an old voice that sound together keep their times against one another
    for n, voice in enumerate(v for old in chunk for v in old.voices.values()):
        if overlapping(voice):
            together.update((id(e), n) for e in voice)
    for b in out:
        for k, evs in b.voices.items():
            pos, shift = F(0), {}
            for e in evs:
                at = pos
                if id(e) in together:
                    at = max(e.onset + shift.setdefault(together[id(e)], pos - e.onset), F(0))
                e.pre = [(at + t - e.onset, el) for t, el in e.pre]
                e.onset = at
                if not e.grace:
                    pos = max(pos, at + e.dur)
    keep_outside_notes(chunk, out)
    return out


def keep_outside_notes(chunk, out):
    """What the old bars held outside their notes goes into the bars cut from them."""
    for i, old in enumerate(chunk):
        events = [e for evs in old.voices.values() for e in evs]
        holds = [b for b in out if any(e in events for evs in b.voices.values() for e in evs)]
        first, final = (holds[0], holds[-1]) if holds else (out[0], out[-1])
        inner = (old.head if i else []) + (old.tail if i < len(chunk) - 1 else [])
        for el in inner:
            if el.tag != "barline":
                first.marks.append((F(0), el))
            elif len(el):
                first.changes.append(
                    "could not keep %s of a bar line that was cut again" % named(el[-1])
                )
        for t, el in old.marks:
            final.marks.append((None, el))
            if t is not None:
                final.changes.append("could not keep %s at its time: put at the end" % named(el))


def split_bar(b, at):
    second = Bar.made(b.number, b.div, ["second half of a bar of double length"])
    second.tail, b.tail = b.tail, []
    second.marks = [
        (None if t is None else t - at, el) for t, el in b.marks if t is None or t >= at
    ]
    b.marks = [(t, el) for t, el in b.marks if t is not None and t < at]
    for k in list(b.voices):
        late = [e for e in b.voices[k] if e.onset >= at]
        b.voices[k] = [e for e in b.voices[k] if e.onset < at]
        for e in late:
            e.onset -= at
            e.pre = [(t - at, el) for t, el in e.pre]
        if late:
            second.voices[k] = late
    b.changes.append("first half of a bar of double length")
    return [b, second]


def join_bars(a, b):
    whole = max(a.length(k) for k in a.voices)
    for k in a.voices:
        end = a.length(k)
        for e in b.voices[k]:
            e.onset += end
            e.pre = [(t + end, el) for t, el in e.pre]
            a.voices[k].append(e)
    a.marks = [(whole if t is None else t, el) for t, el in a.marks]
    a.marks += [(None if t is None else t + whole, el) for t, el in b.marks]
    for el in a.tail:
        if len(el):
            a.changes.append("could not keep %s of the false bar line" % named(el[-1]))
    a.tail = b.tail
    a.changes.append("joined with the next bar (false bar line)")


# ---------------------------------------------------------------- rhythm
def measure_rest(e, nominal):
    return e.rest and (
        e.notes[0].find("rest").get("measure") == "yes"
        or e.notes[0].findtext("type") in (None, "whole")
    )


def edits_for(evs):
    """Every single change of duration that can be made: (cost, delta, {event index: new duration}, kind, text)."""
    out = []
    for i, e in enumerate(evs):
        if e.grace:
            continue
        s = shape(e.dur)
        if s is None:
            continue
        base, dots, tup = s
        cand = []
        if dots == 0:
            cand.append((e.dur * F(3, 2), "dot added"))
        else:
            cand.append((base * tup, "dot dropped"))
        cand += [(e.dur * 2, "value doubled"), (e.dur / 2, "value halved")]
        for new, what in cand:
            if shape(new) is not None and new <= 8:
                out.append(
                    (
                        1,
                        new - e.dur,
                        {i: new},
                        what,
                        "%s on event %d (%s to %s)" % (what, i + 1, e.dur, new),
                    )
                )
        if e.rest:
            out.append(
                (
                    1,
                    -e.dur,
                    {i: F(0)},
                    "rest removed",
                    "rest of %s removed (event %d)" % (e.dur, i + 1),
                )
            )
    for i in range(len(evs) - 2):
        g = evs[i : i + 3]
        if any(e.grace for e in g) or len({e.dur for e in g}) != 1:
            continue
        s = shape(g[0].dur)
        if s is None or s[1]:
            continue
        d = g[0].dur
        if s[2] == 1:
            out.append(
                (
                    1,
                    -d,
                    {i + j: d * F(2, 3) for j in range(3)},
                    "triplet",
                    "events %d-%d marked as a triplet" % (i + 1, i + 3),
                )
            )
        elif s[2] == F(2, 3):
            out.append(
                (
                    1,
                    3 * (d * F(3, 2) - d),
                    {i + j: d * F(3, 2) for j in range(3)},
                    "triplet unmarked",
                    "triplet on events %d-%d removed" % (i + 1, i + 3),
                )
            )
    return out


def overlapping(evs) -> bool:
    """Whether notes of one voice sound together: an engine may give two lines one voice number."""
    end = F(0)
    for e in sorted((e for e in evs if not e.grace), key=lambda e: e.onset):
        if e.onset < end:
            return True
        end = e.onset + e.dur
    return False


def with_durations(evs, changes, insert=None):
    """The voice after the changes, as [(onset, duration, x, rest)]; insert = (position, duration) of a new rest."""
    pos, out = evs[0].onset if evs else F(0), []
    prev_end = pos
    for i, e in enumerate(evs):
        if insert and insert[0] == i:
            out.append((pos, insert[1], None, True))
            pos += insert[1]
        gap = e.onset - prev_end
        pos += max(gap, 0)
        prev_end = e.onset + e.dur
        d = changes.get(i, e.dur)
        if not e.grace and d:
            out.append((pos, d, e.x, e.rest))
            pos += d
    if insert and insert[0] == len(evs):
        out.append((pos, insert[1], None, True))
    return out


def agreement(seq, others):
    """Notes printed at the same place on other staves should start at the same time."""
    score = 0
    for onset, _, x, _ in seq:
        if x is None:
            continue
        near = [(abs(x - ox), oo) for oo, ox in others if abs(x - ox) <= CFG["x_tolerance"]]
        if near:
            score += 1 if any(oo == onset for _, oo in near) else -1
    return score


def spacing(seq):
    """Longer notes are given more room: count neighbouring pairs whose spacing contradicts their values."""
    gaps = [
        (seq[i][1], seq[i + 1][2] - seq[i][2])
        for i in range(len(seq) - 1)
        if seq[i][2] is not None and seq[i + 1][2] is not None and seq[i + 1][2] > seq[i][2]
    ]
    bad = 0
    for (d1, g1), (d2, g2) in itertools.combinations(gaps, 2):
        if d1 > d2 and g1 < g2 * CFG["spacing_slack"]:
            bad += 1
        elif d2 > d1 and g2 < g1 * CFG["spacing_slack"]:
            bad += 1
    return -bad


def off_beat_tuplets(evs, changes):
    """Tuplets made by a repair that do not start on a multiple of their own total length."""
    bad = 0
    idx = sorted(changes)
    if len(idx) % 3 or not idx:
        return 0
    seq = with_durations(evs, changes)
    onset = {}
    k = 0
    for i, e in enumerate(evs):
        if not e.grace and changes.get(i, e.dur):
            onset[i] = seq[k][0]
            k += 1
    for j in range(0, len(idx), 3):
        d = changes[idx[j]]
        s = shape(d)
        if s and s[2] == F(2, 3) and (onset[idx[j]] / (3 * d)).denominator != 1:
            bad += 1
    return bad


def candidates(evs, target, others):
    """Every smallest set of changes that makes the voice end at target, best first:
    [(rank, changes, insert, text, sequence)], and the number of edits each uses."""
    end = max(e.onset + e.dur for e in evs)
    diff = target - end
    singles = edits_for(evs)
    found, cost = {}, 0
    for cost in range(1, CFG["max_cost"] + 1):
        cands = []
        if cost == 1:
            cands = [(c[2], None, [c[4]]) for c in singles if c[1] == diff]
            if diff > 0 and shape(diff) is not None:
                cands += [
                    ({}, (at, diff), ["rest of %s added before event %d" % (diff, at + 1)])
                    for at in (0, len(evs))
                ]
        else:
            for a, b in itertools.combinations(singles, 2):
                if a[1] + b[1] == diff and not set(a[2]) & set(b[2]) and a[3] == b[3]:
                    cands.append(({**a[2], **b[2]}, None, [a[4], b[4]]))
        for changes, insert, text in cands:
            seq = with_durations(evs, changes, insert)
            key = tuple((o, d) for o, d, _, _ in seq)
            rank = (
                agreement(seq, others),
                -off_beat_tuplets(evs, changes),
                spacing(seq) if CFG["use_spacing"] else 0,
            )
            if key not in found or rank > found[key][0]:
                found[key] = (rank, changes, insert, text, seq)
        if found:
            break
    return sorted(found.values(), key=lambda v: v[0], reverse=True), cost


def between(a, b):
    """Agreement of two repaired voices with each other."""
    return agreement(a, [(o, x) for o, _, x, _ in b if x is not None])


def solve_bar(wanted):
    """Choose the repairs of all inconsistent voices of a bar together: [(evs, list of candidates, cost)].
    Returns for each voice either (changes, insert, text) or a reason for leaving it."""
    lists = []
    for evs, cands, cost in wanted:
        lists.append(cands[:12])
    size = 1
    for c in lists:
        size *= max(1, len(c))
    live = [i for i, c in enumerate(lists) if c]
    result = [None] * len(wanted)
    for i, (evs, cands, cost) in enumerate(wanted):
        if not cands:
            result[i] = (None, "no small change of durations fills the bar")
    if not live:
        return result
    if size > CFG["joint_limit"]:
        lists = [c[:3] for c in lists]
    scored = []
    for combo in itertools.islice(
        itertools.product(*(range(len(lists[i])) for i in live)), CFG["joint_limit"]
    ):
        pick = [lists[i][c] for i, c in zip(live, combo)]
        agree = sum(p[0][0] for p in pick) + sum(
            between(a[4], b[4]) for a, b in itertools.permutations(pick, 2)
        )
        scored.append(((agree, sum(p[0][1] for p in pick), sum(p[0][2] for p in pick)), combo))
    scored.sort(key=lambda v: v[0], reverse=True)
    top = [c for r, c in scored if r == scored[0][0]]
    for n, i in enumerate(live):
        choices = {c[n] for c in top}
        if len(choices) != 1:
            result[i] = (None, "%d equally good rhythm repairs" % len(choices))
            continue
        rank, changes, insert, text, seq = lists[i][choices.pop()]
        rest = [o for j in live if j != i for o in lists[j][top[0][live.index(j)]][4:]]
        support = rank[0] + sum(between(seq, r) for r in rest)
        if wanted[i][2] == 2 and support <= 0:
            result[i] = (None, "only a two-note repair without support from another staff")
        else:
            result[i] = ((changes, insert, text), None)
    return result


def rebuild(evs, changes, insert, marks):
    """The voice after the changes. What stood before a rest that goes moves to the next note, or
    into `marks` with its time."""
    seq, out, carried = list(evs), [], []
    pos = seq[0].onset
    prev_end = pos
    template = seq[0].notes[0]
    for i in range(len(seq) + 1):
        if insert and insert[0] == i:
            n = etree.Element("note")
            etree.SubElement(n, "rest")
            etree.SubElement(n, "duration").text = "0"
            for tag in ("voice", "staff"):
                if template.findtext(tag):
                    etree.SubElement(n, tag).text = template.findtext(tag)
            r = Event(pos, insert[1], [n], [])
            out.append(r)
            pos += insert[1]
        if i == len(seq):
            break
        e = seq[i]
        pos += max(e.onset - prev_end, 0)
        prev_end = e.onset + e.dur
        d = changes.get(i, e.dur)
        if not e.grace and not d:
            carried += e.pre
            continue
        e.onset, e.dur = pos, d
        e.pre, carried = carried + e.pre, []
        out.append(e)
        pos += d
    marks.extend(carried)
    return out


def nominal_lengths(parts):
    """The bar length in force at each bar index: the time signature most parts read, checked against what the
    bars actually hold; a change of signature that the following bars do not bear out is ignored."""
    n = max(len(p) for p in parts)
    declared = [None] * n
    for i in range(n):
        votes = Counter()
        for bars in parts:
            if i < len(bars):
                for h in bars[i].head:
                    t = h.find("time") if h.tag == "attributes" else None
                    if t is not None and t.findtext("beats"):
                        votes[F(int(t.findtext("beats")) * 4, int(t.findtext("beat-type")))] += 1
        if votes:
            declared[i] = votes.most_common(1)[0][0]
    holds = [
        [bars[i].length(k) for bars in parts if i < len(bars) for k in bars[i].voices]
        for i in range(n)
    ]
    every = Counter(x for h in holds for x in h)
    total = sum(every.values())
    current = declared[0]
    if total:
        mode, count = every.most_common(1)[0]
        if current is None or (every[current] < 0.3 * total and count > 0.5 * total):
            current = mode
    changes = [i for i in range(1, n) if declared[i] is not None and declared[i] != current]
    out, i = [], 0
    for i in range(n):
        if i in changes:
            end = next((j for j in changes if j > i), n)
            seen = [x for h in holds[i:end] for x in h]
            if seen.count(declared[i]) > seen.count(current) and seen.count(declared[i]) * 2 > len(
                seen
            ):
                current = declared[i]
        out.append(current or F(4))
    return out


def repair_rhythm(parts, lengths):
    n = max(len(p) for p in parts)
    for i in range(n):
        target = lengths[i]
        here = [(p, bars[i]) for p, bars in enumerate(parts) if i < len(bars)]
        voices = [(p, b, k) for p, b in here for k in sorted(b.voices)]
        if not voices:
            continue
        held = {(p, k): b.length(k) for p, b, k in voices}
        full = [v for v in voices if held[v[0], v[2]] == target]
        # a shorter bar at the edge of the page, or two halves of a bar divided by a repeat, is as printed
        short = {
            held[p, k]
            for p, b, k in voices
            if not (len(b.voices[k]) == 1 and measure_rest(b.voices[k][0], target))
        }
        if len(short) == 1 and not full:
            s = short.pop()
            partner = any(
                0 <= j < n
                and any(
                    j < len(q)
                    and q[j].voices
                    and {q[j].length(k) for k in q[j].voices} == {target - s}
                    for q in parts
                )
                for j in (i - 1, i + 1)
            )
            if s < target and (i == 0 or i == n - 1 or partner) and len(voices) > 0:
                continue
        wanted, targets = [], []
        for p, b, k in voices:
            evs = b.voices[k]
            end = held[p, k]
            if end == target or all(e.grace for e in evs):
                continue
            if len(evs) == 1 and evs[0].rest and measure_rest(evs[0], target):
                if evs[0].dur != target:
                    evs[0].dur = target
                    evs[0].notes[0].find("rest").set("measure", "yes")
                continue
            # a second voice that stops early is as printed when another voice on its staff fills the bar
            if end < target and any(
                q == p and kk[0] == k[0] and kk != k and held[q, kk] == target
                for q, _, kk in voices
            ):
                continue
            # the edits below assume one note follows another
            if overlapping(evs):
                b.doubts.append(
                    "a voice holds notes that sound together, so its rhythm is left as read "
                    "(voice holds %s, bar %s)" % (end, target)
                )
                continue
            others = [
                (e.onset, e.x)
                for q, c, kk in voices
                if (q, kk) != (p, k) and held[q, kk] == target
                for e in c.voices[kk]
                if e.x is not None and not e.grace
            ]
            cands, cost = candidates(evs, target, others)
            wanted.append((evs, cands, cost))
            targets.append((b, k, end))
        for (b, k, end), (evs, _, _), (solution, why) in zip(targets, wanted, solve_bar(wanted)):
            if solution is None:
                b.doubts.append("%s (voice holds %s, bar %s)" % (why, end, target))
            else:
                changes, insert, text = solution
                b.voices[k] = rebuild(evs, changes, insert, b.marks)
                b.changes.extend(text)


# ---------------------------------------------------------------- writing
def write_note(n, e):
    if e.grace:
        return
    n.find("duration").text = str(int(e.dur * DIV))
    s = shape(e.dur)
    for tag in ("type", "dot", "time-modification"):
        for c in n.findall(tag):
            if tag == "type" and s is None:
                continue
            n.remove(c)
    if s is None or (e.rest and n.find("rest").get("measure") == "yes"):
        return
    base, dots, tup = s
    anchor = n.find("voice") if n.find("voice") is not None else n.find("duration")
    ty = etree.Element("type")
    ty.text = TYPE_NAMES[base]
    anchor.addnext(ty)
    at = ty
    for _ in range(dots):
        d = etree.Element("dot")
        at.addnext(d)
        at = d
    if tup != 1:
        tm = etree.Element("time-modification")
        etree.SubElement(tm, "actual-notes").text = str(tup.denominator)
        etree.SubElement(tm, "normal-notes").text = str(tup.numerator)
        acc = n.find("accidental")
        (acc if acc is not None else at).addnext(tm)


def write_bar(b, number, first):
    """The measure: element by element as read where no note moved, else written from its voices."""
    m = etree.Element("measure", dict(b.attrib, number=str(number)))
    if b.source is not None and b.layout() == b.read:
        children = b.source
    else:
        children = written_from_voices(b)
    for child in children:
        if child.tag == "attributes" and not first:
            divisions = child.find("divisions")
            if divisions is not None:
                child.remove(divisions)
                if not len(child):
                    continue
        m.append(child)
    if first and m.find("attributes/divisions") is None:
        att = m.find("attributes")
        if att is None:
            att = etree.Element("attributes")
            m.insert(sum(c.tag == "print" for c in m), att)
        d = etree.Element("divisions")
        d.text = str(DIV)
        att.insert(0, d)
    return m


def written_from_voices(b) -> list:
    out = list(b.head)
    cursor = F(0)

    def go(to):
        nonlocal cursor
        if to != cursor:
            step = etree.Element("forward" if to > cursor else "backup")
            etree.SubElement(step, "duration").text = str(int(abs(to - cursor) * DIV))
            out.append(step)
            cursor = to

    end = F(0)
    for k in sorted(b.voices):
        evs = b.voices[k]
        if not evs:
            continue
        go(F(0))
        for e in evs:
            # back as well as forward: one voice number may hold notes that sound together
            if e.onset != cursor:
                go(e.onset)
            for t, el in e.pre:
                out.append(el)
                if t != e.onset:
                    b.changes.append(
                        "%s kept before the same note, now %s quarters into the bar"
                        % (named(el), e.onset)
                    )
            for n in e.notes:
                if not e.grace and n.find("duration") is None:
                    etree.SubElement(n, "duration")
                if not e.grace:
                    write_note(n, e)
                out.append(n)
            if not e.grace:
                cursor += e.dur
        end = max(end, cursor)
    end = max([end] + [t for t, _ in b.marks if t is not None and not b.voices])
    for t, el in sorted(b.marks, key=lambda x: end if x[0] is None else min(x[0], end)):
        if t is not None and t > end:
            b.changes.append("could not keep %s at its time: put at the end" % named(el))
        go(end if t is None else min(t, end))
        out.append(el)
    return out + b.tail


SILENT = "a voice is silent for part of the bar with no rest written: a note may be missing"


def silent_gap(b) -> bool:
    """A voice skips time, which write_bar fills with <forward>: a length made up, not read."""
    for evs in b.voices.values():
        pos = F(0)
        for e in evs:
            if e.onset > pos:
                return True
            if not e.grace:
                pos = e.onset + e.dur
    return False


def layout_check(parts, part_staves, log, report):
    """Homr's own count of staves found on the page against the staves it wrote out."""
    found = re.search(r"Found (\d+) staffs", log)
    if not found or "Staffs are hidden" in log:
        return
    gone = re.search(r"Removed (\d+) duplicate", log)
    found = int(found.group(1)) - (int(gone.group(1)) if gone else 0)
    systems = max(system_index(p)[-1] + 1 for p in parts if p)
    written = sum(part_staves) * systems
    if found > written and not any("unfolded" in s for s in report["structure"]):
        report["page_flags"].append(
            "%d staves found on the page, %d written out: a staff may be missing" % (found, written)
        )


def repair(root, log=""):
    report = dict(structure=[], page_flags=[])
    parts, part_staves = [], []
    for part in root.findall("part"):
        div, bars = 1, []
        clefs = {}
        for m in part.findall("measure"):
            b = Bar(m, div)
            div = b.div
            bars.append(b)
            for h in b.head:
                if h.tag == "attributes":
                    for c in h.findall("clef"):
                        clefs.setdefault(
                            c.get("number", "1"), (c.findtext("sign"), c.findtext("line"))
                        )
        staves = int(part.findtext(".//attributes/staves") or 1)
        if staves == 2:
            bars, unfolded = unfold_split_staff(bars, clefs, report)
            if unfolded:
                staves = 1
                for b in bars:
                    for h in b.head:
                        if h.tag == "attributes":
                            for c in h.findall("clef"):
                                if c.get("number") == "2":
                                    h.remove(c)
                                    b.changes.append("could not keep the clef of the second staff")
                            for c in h.findall("staves"):
                                h.remove(c)
        parts.append(bars)
        part_staves.append(staves)
    layout_check(parts, part_staves, log, report)
    if CFG["enforce_accidentals"]:
        for bars in parts:
            for b, k in zip(bars, read_keys(bars)):
                enforce_accidentals(b, k, report)
    lengths = nominal_lengths(parts)
    equalise_bars(parts, lengths[0], report)
    if CFG["realign"]:
        realign_by_position(parts, report)
    lengths = nominal_lengths(parts)
    repair_rhythm(parts, lengths)
    for part, bars in zip(root.findall("part"), parts):
        for m in part.findall("measure"):
            part.remove(m)
        for i, b in enumerate(bars, 1):
            part.append(write_bar(b, i, i == 1))
    n = max(len(p) for p in parts)
    states = []
    for i in range(n):
        doubts, changes = list(report["page_flags"]), []
        for pi, bars in enumerate(parts):
            if i < len(bars):
                doubts += ["part %d: %s" % (pi + 1, d) for d in bars[i].doubts]
                if silent_gap(bars[i]):
                    doubts.append("part %d: %s" % (pi + 1, SILENT))
                changes += ["part %d: %s" % (pi + 1, c) for c in bars[i].changes]
        state = "doubtful" if doubts else "repaired" if changes else "consistent"
        states.append(dict(bar=i + 1, state=state, changes=changes, doubts=doubts))
    report["bars"] = states
    return report
