"""Join separately read parts into one score, stretch by stretch.

An anchor is something printed at a barline that every part shows: a repeat, a double or final bar, a change
of time or key, a rehearsal mark, words. Between two anchors the parts are joined when none of them has an
unread page there, their bar counts agree and the harmony does not fit better with one part moved against the
others. Every other stretch is padded, marked and listed for a person, by part, page and bar.
"""

from __future__ import annotations

import copy
from dataclasses import dataclass, field

from lxml import etree

from . import mxml
from .repair import REBUILT

# the harmony check: values fixed on development data (Beethoven Op. 18 Nos. 2-6)
SHIFTS = (-2, -1, 1, 2)
WINDOW = 16  # bars
IN_WINDOW = 10  # of them that can be compared at all
MARGIN = (
    0.13  # a window speaks against a stretch from this much better fit; the whole stretch from any
)
ENOUGH = 4  # comparable bars below which a sounding part is not checked at all
CONSONANT = {0, 3, 4, 5, 7, 8, 9}  # semitones between pitch classes
NEAR = 4  # bars: the same mark this close in two parts, but not at one bar, is a disagreement
PITCH = dict(C=0, D=2, E=4, F=5, G=7, A=9, B=11)


@dataclass
class Bar:
    measures: list  # one per staff-part of this part's reading
    page: str  # as shown to a person: "3", "3a"
    number: int  # of the bar on that page, from 1
    notes: list = field(default_factory=list)  # (onset, duration, pitch class), in quarter notes
    info: dict | None = None  # the pipeline's record of this bar
    rest: int = 0  # on the first bar of a rest written once: the bars it was counted as
    doubt: str = ""  # why the number of bars here cannot be relied on


@dataclass
class Gap:
    page: str
    why: str


def page_bars(root, page: str, infos=()) -> list[Bar]:
    """The bars of one page's reading. A multi-bar rest written once gets the bars it stands for."""
    parts = root.findall("part")
    measures = [p.findall("measure") for p in parts]
    contents = [mxml.bars(p) for p in parts]
    count = max((len(m) for m in measures), default=0)
    out: list[Bar] = []
    lengths = _bar_lengths(parts)
    for i in range(count):
        column = [m[i] if i < len(m) else etree.Element("measure") for m in measures]
        notes = [
            (float(onset), float(duration), (PITCH.get(step, 0) + alter) % 12)
            for c in contents
            if i < len(c)
            for (step, alter, _), onset, duration in c[i]["notes"]
            if duration
        ]
        info = infos[i] if i < len(infos) else None
        out.append(Bar(column, page, i + 1, notes, info))
    k = 0
    while k < len(out):
        length = _rest_length(out[k])
        if length > 1:
            written = 1
            while written < length and k + written < len(out) and _is_rest(out[k + written]):
                written += 1
            if written == 1:  # written once: add the others, so that counts mean bars
                own = lengths[out[k].number - 1]
                out[k].rest = length
                out[k + 1 : k + 1] = [
                    Bar([_rest_measure(d) for d in own], page, out[k].number, [], out[k].info)
                    for _ in range(length - 1)
                ]
                written = length
            elif written < length:
                out[k].doubt = f"a rest of {length} bars is written out as {written}"
            k += written
        else:
            k += 1
    return out


def _rest_length(bar: Bar) -> int:
    text = (bar.measures[0].findtext("attributes/measure-style/multiple-rest") or "").strip()
    return int(text) if text.isdigit() else 0


def _is_rest(bar: Bar) -> bool:
    return not bar.notes and all(m.find("note/pitch") is None for m in bar.measures)


def _bar_lengths(parts) -> list[list[int]]:
    """Per bar and staff-part, a whole bar's duration in the divisions in force there."""
    columns = []
    for part in parts:
        divisions, beats, unit, own = 1, 4, 4, []
        for measure in part.findall("measure"):
            divisions = int(float(measure.findtext("attributes/divisions") or divisions)) or 1
            try:
                time = measure.find("attributes/time")
                if time is not None and time.findtext("beats"):
                    beats = sum(int(x) for x in time.findtext("beats").split("+"))
                    unit = int(time.findtext("beat-type"))
            except (TypeError, ValueError):
                pass
            own.append(max(1, round(divisions * beats * 4 / max(1, unit))))
        columns.append(own)
    count = max((len(c) for c in columns), default=0)
    return [[c[min(i, len(c) - 1)] if c else 4 for c in columns] for i in range(count)]


def _rest_measure(duration: int):
    m = etree.Element("measure")
    note = etree.SubElement(m, "note")
    etree.SubElement(note, "rest", measure="yes")
    etree.SubElement(note, "duration").text = str(duration)
    return m


# ---- anchors --------------------------------------------------------------------------------------
def tokens(items: list) -> list[tuple[int, str]]:
    """(boundary, what) for everything a reading shows at a barline; boundary i is before item i."""
    out = set()
    time = key = None
    for i, item in enumerate(items):
        if isinstance(item, Gap):
            time = key = None  # a change behind an unread page cannot be placed
            continue
        m = item.measures[0]
        t = m.find("attributes/time")
        if t is not None and t.findtext("beats"):
            now = f"{t.findtext('beats')}/{t.findtext('beat-type')}"
            if time and now != time:
                out.add((i, f"change to {now} time"))
            time = now
        k = m.findtext("attributes/key/fifths")
        if k is not None and k.strip().lstrip("-").isdigit():
            if key is not None and int(k) != key:
                out.add((i, f"key change by {int(k) - key:+d}"))
            key = int(k)
        for mark in m.iter("rehearsal"):
            out.add((i, f"rehearsal mark {(mark.text or '').strip()}"))
        for words in m.findall("direction/direction-type/words"):
            text = " ".join((words.text or "").lower().split()).strip(" .")
            if len(text) > 3:
                out.add((i, f"words '{text}'"))
        for barline in m.findall("barline"):
            repeat = barline.find("repeat")
            style = barline.findtext("bar-style")
            if repeat is not None:
                if repeat.get("direction") == "backward":
                    out.add((i + 1, "end of a repeat"))
                else:
                    out.add((i, "start of a repeat"))
            elif barline.get("location", "right") == "right":
                if style == "light-light":
                    out.add((i + 1, "double bar"))
                elif style in ("light-heavy", "heavy-heavy"):  # homr writes either for a close
                    out.add((i + 1, "final bar"))
    return sorted(out)


def _unique_matches(a: list[str], b: list[str]) -> list[tuple[int, int]]:
    """The pairs that every longest common subsequence makes the same way: leftmost equals rightmost."""

    def leftmost(x, y):
        n, m = len(x), len(y)
        table = [[0] * (m + 1) for _ in range(n + 1)]
        for i in range(n - 1, -1, -1):
            for j in range(m - 1, -1, -1):
                table[i][j] = (
                    table[i + 1][j + 1] + 1
                    if x[i] == y[j]
                    else max(table[i + 1][j], table[i][j + 1])
                )
        pairs, i, j = [], 0, 0
        while i < n and j < m:
            if x[i] == y[j] and table[i][j] == table[i + 1][j + 1] + 1:
                pairs.append((i, j))
                i, j = i + 1, j + 1
            elif table[i + 1][j] >= table[i][j + 1]:
                i += 1
            else:
                j += 1
        return pairs

    first = leftmost(a, b)
    last = [(len(a) - 1 - i, len(b) - 1 - j) for i, j in leftmost(a[::-1], b[::-1])]
    return sorted(set(first) & set(last))


def anchors(readings: list[list]) -> list[tuple[str, list[int]]]:
    """(what, [boundary in each part]) for the marks every part shows, in order."""
    marks = [tokens(items) for items in readings]
    kinds = [[what for _, what in m] for m in marks]
    found = {i: [i] for i in range(len(marks[0]))}
    for other in kinds[1:]:
        pairs = dict(_unique_matches(kinds[0], other))
        found = {i: seen + [pairs[i]] for i, seen in found.items() if i in pairs}
    out, at = [], [0] * len(readings)
    for i in sorted(found):
        where = [marks[p][j][0] for p, j in enumerate(found[i])]
        if all(w >= a for w, a in zip(where, at, strict=True)):
            out.append((marks[0][i][1], where))
            at = where
    return out


def conflicts(marks: list[list[tuple[int, str]]], names: list[str]) -> list[str]:
    """Marks that two parts show a few bars apart, in stretches of equal length.

    A mark that a part merely lacks says nothing: readings miss marks. The same mark at another bar in
    each of two parts says that bars were lost or gained between the parts.
    """
    found = []
    strong = sorted({w for m in marks for _, w in m if not w.startswith("words ")})
    for what in strong:
        at = [{i for i, w in m if w == what} for m in marks]
        for p in range(len(at)):
            for q in range(p + 1, len(at)):
                if any(abs(a - b) <= NEAR for a in at[p] - at[q] for b in at[q] - at[p]):
                    found.append(f"{names[p]} and {names[q]} show the {what} at different bars")
    return found


# ---- is a stretch of equal length really in step? -------------------------------------------------
def _fit(bar: Bar, others: list[Bar]) -> float | None:
    """How consonant a bar is with what the other parts sound at the same time (0 to 1)."""
    total = good = 0.0
    for onset, duration, pitch in bar.notes:
        for other in others:
            for start, length, sounding in other.notes:
                both = min(onset + duration, start + length) - max(onset, start)
                if both > 0:
                    total += both
                    good += both if (pitch - sounding) % 12 in CONSONANT else 0
    return good / total if total else None


def out_of_step(columns: list[list[Bar]]) -> list[tuple[int, int, int, int]]:
    """(part, shift, first, end) where a part fits the others better moved by `shift` bars than as it is.

    Equal counts do not show that a stretch is in step: a mark read a bar off moves a whole part, and
    a bar lost and another gained move what lies between them. The first shows over the whole stretch,
    the second, if the two are far enough apart, in a window.
    """
    length = len(columns[0]) if columns else 0
    found = []
    for p, part in enumerate(columns):
        others = [[c[k] for i, c in enumerate(columns) if i != p] for k in range(length)]
        here = [_fit(part[k], others[k]) for k in range(length)]
        for shift in SHIFTS:
            gains = []
            for k in range(length):
                moved = _fit(part[k + shift], others[k]) if 0 <= k + shift < length else None
                gains.append(None if moved is None or here[k] is None else moved - here[k])
            seen = [g for g in gains if g is not None]
            if len(seen) >= ENOUGH and sum(seen) / len(seen) > 0:
                found.append((p, shift, 0, length))
                continue
            for start in range(max(0, length - WINDOW) + 1):
                seen = [g for g in gains[start : start + WINDOW] if g is not None]
                if len(seen) >= IN_WINDOW and sum(seen) / len(seen) > MARGIN:
                    found.append((p, shift, start, min(length, start + WINDOW)))
                    break
    return found


def unchecked(columns: list[list[Bar]]) -> list[int]:
    """Parts that sound here but in too few bars, beside the others, to be checked against them."""
    out = []
    for p, part in enumerate(columns):
        others = [[c[k] for i, c in enumerate(columns) if i != p] for k in range(len(part))]
        seen = sum(_fit(bar, o) is not None for bar, o in zip(part, others, strict=True))
        if any(bar.notes for bar in part) and seen < ENOUGH:
            out.append(p)
    return out


def rebuilt(bar: Bar) -> bool:
    """Whether repair put together anew the staff or bar lines this bar stands on."""
    return any(text in note for note in (bar.info or {}).get("notes", ()) for text in REBUILT)


# ---- the join -------------------------------------------------------------------------------------
def _span(items: list) -> str:
    """The pages and bars a person has to look at."""
    bars = [b for b in items if isinstance(b, Bar)]
    gaps = [g for g in items if isinstance(g, Gap)]
    parts = []
    if bars:
        first, last = bars[0], bars[-1]
        if first.page == last.page:
            parts.append(f"page {first.page} bars {first.number}-{last.number} ({len(bars)} bars)")
        else:
            parts.append(
                f"page {first.page} bar {first.number} to page {last.page} bar {last.number} "
                f"({len(bars)} bars)"
            )
    else:
        parts.append("no bars")
    parts += [f"page {g.page} not read ({g.why})" for g in gaps]
    return ", ".join(parts)


def _suggestion(names, segments, counts) -> str:
    """One part differs from a count all others share and has one long rest there: its length may be wrong."""
    for p, n in enumerate(counts):
        rest = [c for i, c in enumerate(counts) if i != p]
        if len(rest) > 1 and len(set(rest)) == 1 and n != rest[0]:
            long = [b for b in segments[p] if isinstance(b, Bar) and _rest_length(b) > 1]
            if len(long) == 1 and _rest_length(long[0]) + rest[0] - n >= 1:
                return (
                    f". To check: {names[p]}'s rest of {_rest_length(long[0])} bars on page "
                    f"{long[0].page} (bar {long[0].number}) may be of "
                    f"{_rest_length(long[0]) + rest[0] - n}"
                )
    return ""


def join(readings: list[list], names: list[str], scanned: bool = True) -> dict:
    """One score from the parts' readings (lists of Bar and Gap).

    `scanned`: some part was read from a scan, where a mark can be read a bar off; then a stretch too
    short for the harmony check is not joined either.

    Returns root, bars (per score bar: {"joined": bool, "sources": [Bar or None per part]}), points (the
    stretches a person must look at, as text), held (their places), anchors (how many marks all parts agree
    on) and unread (some page of a part was not read).
    """
    found = anchors(readings)
    ends = [("the beginning", [0] * len(readings))] + found
    ends.append(("the end", [len(r) for r in readings]))
    out: list[list] = [[] for _ in readings]
    record, points, held = [], [], []
    marks = [tokens(items) for items in readings]
    for number, ((before, a), (after, b)) in enumerate(zip(ends, ends[1:], strict=False)):
        segments = [r[i:j] for r, i, j in zip(readings, a, b, strict=True)]
        if not any(segments):
            continue
        counts = [sum(isinstance(x, Bar) for x in s) for s in segments]
        gap = [any(isinstance(x, Gap) for x in s) for s in segments]
        length = max(counts)
        why = []
        if any(gap):
            why.append(
                "an unread page in " + ", ".join(n for n, g in zip(names, gap, strict=True) if g)
            )
        if len({c for c, g in zip(counts, gap, strict=True) if not g}) > 1:
            why.append("bar counts differ")
        start = len(record)
        why += [
            f"{n}: {x.doubt} (page {x.page} bar {x.number})"
            for n, seg in zip(names, segments, strict=True)
            for x in seg
            if isinstance(x, Bar) and x.doubt
        ]
        for n, seg in zip(names, segments, strict=True):
            anew = next((x for x in seg if isinstance(x, Bar) and rebuilt(x)), None)
            if anew:
                why.append(
                    f"{n}: its staff or bar lines had to be rebuilt, so bars may be split or "
                    f"missing (first at page {anew.page} bar {anew.number})"
                )
        if not why:
            short = [names[p] for p in unchecked(segments)] if scanned else []
            if short:
                why.append("too few bars to check by ear that " + ", ".join(short) + " is in step")
            why += conflicts(
                [
                    [(at - i, w) for at, w in m if i < at < j]
                    for m, i, j in zip(marks, a, b, strict=True)
                ],
                names,
            )
            for p, shift, first, end in out_of_step(segments):
                why.append(
                    f"{names[p]} fits the other parts better {abs(shift)} "
                    f"bar{'s' if abs(shift) > 1 else ''} {'earlier' if shift > 0 else 'later'} "
                    f"around score bars {start + first + 1}-{start + end}"
                )
        columns = []
        for s, g in zip(segments, gap, strict=True):
            bars = [x for x in s if isinstance(x, Bar)]
            if g:  # what stands before the unread page is placed from the left, what follows from the right
                cut = next(i for i, x in enumerate(s) if isinstance(x, Gap))
                left = sum(isinstance(x, Bar) for x in s[:cut])
                columns.append(bars[:left] + [None] * (length - len(bars)) + bars[left:])
            else:
                columns.append(bars + [None] * (length - len(bars)))
        for k in range(length):
            record.append(dict(joined=not why, stretch=number, sources=[c[k] for c in columns]))
        for p, c in enumerate(columns):
            out[p] += c
        if why:
            padded = [f"{n} {length - c}" for n, c in zip(names, counts, strict=True) if c < length]
            if padded:
                why.append("empty bars put in: " + ", ".join(padded))
            where = (
                f"score bars {start + 1}-{start + length}" if length else f"after score bar {start}"
            )
            held.append(
                f"score bars {start + 1}-{start + length} ("
                + "; ".join(f"{n}: {_span(s)}" for n, s in zip(names, segments, strict=True))
                + ")"
            )
            points.append(
                f"{where}, between {before} and {after}: {'; '.join(why)}. "
                + "; ".join(f"{n}: {_span(s)}" for n, s in zip(names, segments, strict=True))
                + _suggestion(names, segments, counts)
            )
    inferred = [
        f"{n}: page {x.page} bar {x.number}: a rest written once, counted as {x.rest} bars"
        for n, items in zip(names, readings, strict=True)
        for x in items
        if isinstance(x, Bar) and x.rest
    ]
    return dict(
        root=_score(out, names),
        bars=record,
        points=points,
        held=held,
        inferred=inferred,
        anchors=len(found),
        unread=any(isinstance(x, Gap) for items in readings for x in items),
    )


def _score(columns: list[list], names: list[str]):
    roots = []
    labels = []
    for column, name in zip(columns, names, strict=True):
        width = max((len(b.measures) for b in column if b), default=1)
        root = etree.Element("score-partwise", version="4.0")
        parts = [etree.SubElement(root, "part", id=f"X{i}") for i in range(width)]
        for number, bar in enumerate(column, 1):
            for i, part in enumerate(parts):
                if bar and i < len(bar.measures):
                    measure = copy.deepcopy(bar.measures[i])
                else:
                    measure = etree.Element("measure")
                measure.set("number", str(number))
                part.append(measure)
        roots.append(root)
        labels += [name] * width
    return mxml.combine_parts(roots, labels)
