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
