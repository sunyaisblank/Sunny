"""Stage 6: constraints a reading should satisfy. These raise flags; they change nothing."""

from __future__ import annotations

from collections import Counter
from fractions import Fraction

from . import mxml

STEPS = dict(C=0, D=2, E=4, F=5, G=7, A=9, B=11)


def check(root) -> dict:
    """{'flags': [score-wide], 'bars': {number: [flags]}}"""
    parts = root.findall("part")
    read = [mxml.bars(p) for p in parts]
    flags: list[str] = []
    bars: dict[int, list[str]] = {}

    def note(i, text):
        bars.setdefault(i + 1, []).append(text)

    counts = [len(p) for p in read]
    if len(set(counts)) > 1:
        flags.append("parts have different numbers of bars: " + ", ".join(map(str, counts)))
    for pi, part in enumerate(read):
        nominal = None
        for i, b in enumerate(part):
            nominal = b["time"] or nominal
            if nominal:
                wrong = {v: end for v, end in b["voices"].items() if end > nominal}
                if wrong or (b["voices"] and b["length"] < nominal):
                    pickup = i == 0 and not wrong
                    note(
                        i,
                        f"part {pi + 1}: {'pickup or ' if pickup else ''}bar holds {b['length']} "
                        f"quarter notes, the time signature says {nominal}",
                    )
            for (step, alter, octave), _, _ in b["notes"]:
                pitch = 12 * (octave + 1) + STEPS.get(step, 0) + alter
                if not 21 <= pitch <= 108:
                    note(i, f"part {pi + 1}: {step}{octave} is outside the range of a piano")
                if abs(alter) > 1:
                    note(i, f"part {pi + 1}: double sharp or flat")
    if not any(b["time"] for p in read for b in p):
        flags.append("no time signature was read: bar lengths are not checked")
    # keys: staves of one system usually agree; transposing instruments legitimately differ
    for i in range(max(counts, default=0)):
        seen = []
        for pi, part in enumerate(read):
            if i < len(part):
                for staff, fifths in sorted(part[i]["keys"].items()):
                    seen.append((pi + 1, staff, fifths))
        if len({f for _, _, f in seen}) > 1:
            common = Counter(f for _, _, f in seen).most_common(1)[0][0]
            odd = ", ".join(f"part {p} has {f}" for p, _, f in seen if f != common)
            note(
                i,
                f"staves disagree on the key ({odd}, others {common}); may be transposing instruments",
            )
    for pi, part in enumerate(parts):
        current: dict[str, str] = {}
        for i, m in enumerate(part.findall("measure")):
            for clef in m.iter("clef"):
                staff, sign = (
                    clef.get("number", "1"),
                    f"{clef.findtext('sign')}{clef.findtext('line') or ''}",
                )
                if staff in current and current[staff] != sign:
                    note(i, f"part {pi + 1}: clef changes from {current[staff]} to {sign}")
                current[staff] = sign
    return dict(flags=flags, bars=bars)


def reader_agreement(first, second) -> list[bool | None]:
    """For each bar of the first reading: did the second read exactly the same notes somewhere in order?"""
    a, b = mxml.bar_contents(first), mxml.bar_contents(second)

    def sig(c):
        return tuple(sorted((k, Fraction(v)) for k, v in c.items()))

    x, y = [sig(c) for c in a], [sig(c) for c in b]
    # longest common subsequence of bars
    n, m = len(x), len(y)
    table = [[0] * (m + 1) for _ in range(n + 1)]
    for i in range(n - 1, -1, -1):
        for j in range(m - 1, -1, -1):
            table[i][j] = (
                table[i + 1][j + 1] + 1 if x[i] == y[j] else max(table[i + 1][j], table[i][j + 1])
            )
    out, i, j = [False] * n, 0, 0
    while i < n and j < m:
        if x[i] == y[j]:
            out[i] = True
            i, j = i + 1, j + 1
        elif table[i + 1][j] >= table[i][j + 1]:
            i += 1
        else:
            j += 1
    return out


# ---- do separately read parts line up? -----------------------------------------------------------
def landmarks(part) -> dict:
    """What every part of a work shows at the same bar: {kind: {bar (from 1): what}}.

    Keys are compared by where they change, not by what they are: transposing parts differ.
    A multi-bar rest written as one bar is counted as the bars it stands for.
    """
    measures = part.findall("measure")
    out: dict = {k: {} for k in ("metre", "key", "rehearsal mark", "repeat or double barline")}
    at, time, key, skip = 0, None, None, 0
    for number, m in enumerate(measures):
        at += 1
        if skip:
            if _is_rest(m):
                skip -= 1
            else:  # the rest was written once: the bars it stands for are not in the file
                at, skip = at + skip, 0
        t = m.find("attributes/time")
        if t is not None and t.findtext("beats"):
            now = (t.findtext("beats"), t.findtext("beat-type"))
            if time and now != time:
                out["metre"][at] = "/".join(now)
            time = now
        k = m.findtext("attributes/key/fifths")
        if k is not None:
            if key is not None and k != key:
                out["key"][at] = ""
            key = k
        for mark in m.iter("rehearsal"):
            out["rehearsal mark"][at] = (mark.text or "").strip()
        for bar in m.findall("barline"):
            style = bar.findtext("bar-style")
            repeat = bar.find("repeat")
            if repeat is not None:
                after = repeat.get("direction") == "backward"
                out["repeat or double barline"][at + after] = "repeat"
            elif style == "light-light" and number + 1 < len(measures):
                out["repeat or double barline"][at + 1] = "double"
        rest = m.findtext("attributes/measure-style/multiple-rest")
        if rest and rest.strip().isdigit():
            skip = int(rest) - 1
    out["length"] = at + skip
    return out


def _is_rest(measure) -> bool:
    notes = measure.findall("note")
    return bool(notes) and all(n.find("rest") is not None for n in notes)


def alignment(parts: list, names: list[str]) -> tuple[list[str], int]:
    """(what does not line up, how many landmarks all parts agree on) for parts of equal count."""
    seen = [landmarks(p) for p in parts]
    problems, agreed = [], 0
    lengths = [s.pop("length") for s in seen]
    if len(set(lengths)) > 1:
        problems.append(
            "with multi-bar rests counted out, bar counts differ: "
            + ", ".join(f"{n} {c}" for n, c in zip(names, lengths))
        )
    for kind in seen[0]:
        for at in sorted({a for s in seen for a in s[kind]}):
            have = [n for n, s in zip(names, seen) if at in s[kind]]
            if len(have) < len(names):
                lack = [n for n in names if n not in have]
                problems.append(
                    f"bar {at}: {', '.join(have)} {'has' if len(have) == 1 else 'have'} a {kind} "
                    f"there, {', '.join(lack)} not"
                )
            elif kind == "rehearsal mark" and len({s[kind][at] for s in seen}) > 1:
                problems.append(f"bar {at}: the rehearsal marks differ")
            elif kind == "metre" and len({s[kind][at] for s in seen}) > 1:
                problems.append(f"bar {at}: the parts change to different metres")
            else:
                agreed += 1
    return problems, agreed
