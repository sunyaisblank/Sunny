"""What may not be accepted as it stands: bars that the pipeline made rather than read.

A part book that is short where the others are not is padded with empty bars, which would enter the
corpus as silence that nobody wrote. The way out is the review page's corrected file.

A stretch that could not be joined may all the same be in step and need no change. Where no bar was put
in and every page was read, a person can state on the review page which stretches they checked; the
statement is kept in the ledger and holds for exactly the score they were shown.
"""

from __future__ import annotations

from . import mxml
from .common import key_of

WAY_OUT = "Correct the score against the parts and upload it on the review page (Replace)"


def of_join(got: dict) -> dict | None:
    """What a join leaves held, to be kept with the assembled item; None when every bar was joined."""
    if not got["held"]:
        return None
    return dict(
        where="; ".join(got["held"]),
        stretches=list(got["held"]),
        unread=got["unread"],
        padded=any(source is None for row in got["bars"] for source in row["sources"]),
        notes=sounding(got["root"]),
    )


def sounding(root) -> str:
    """The notes of a score and nothing else, so that saving a file again changes nothing here."""
    return key_of(
        [
            [sorted(f"{pitch} {on} {dur}" for pitch, on, dur in b["notes"]) for b in mxml.bars(p)]
            for p in root.findall("part")
        ]
    )


def may_state(held: dict | None) -> bool:
    """Whether a person's statement can stand for a correction: no bar was made up and none is missing."""
    return bool(held) and not held["padded"] and not held["unread"]


def stated(held: dict | None, sha: str | None, statement: dict | None) -> bool:
    """Whether the recorded statement covers every held stretch of exactly this score."""
    return (
        may_state(held)
        and statement is not None
        and bool(statement.get("reviewer"))
        and statement.get("sha") == sha
        and statement.get("stretches") == held["stretches"]
    )


def reason(
    held: dict | None,
    root,
    replacement: dict | None,
    sha: str | None = None,
    statement: dict | None = None,
) -> str:
    """Why this score cannot be accepted, or "". `replacement` is the record of the file now shown,
    `sha` the hash of the score now shown and `statement` the last record of stretches checked."""
    empty = _bars(root, lambda m: m.find("note") is None)
    if empty:
        return (
            f"not accepted: bars with neither a note nor a rest ({empty}). {WAY_OUT}; write a rest "
            "where the source has one" + (f". Not joined: {held['where']}" if held else "")
        )
    if not held:
        return ""
    if replacement is None or sounding(root) == held["notes"]:
        if stated(held, sha, statement):
            return ""
        what = (
            "parts not shown to be in step"
            if replacement is None
            else "the uploaded file has the same notes as the reading, not in step"
        )
        unchanged = (
            ". If the parts are in step there and nothing needs changing, state on the review page "
            "which stretches you checked"
            if may_state(held)
            else ""
        )
        return f"not accepted: {what} at {held['where']}. {WAY_OUT}{unchanged}"
    silent = _bars(root, lambda m: m.find("note/pitch") is None) if held["padded"] else ""
    if silent and _plain(replacement.get("rests", "")) != _plain(silent):
        return (
            "not accepted: empty bars were put into the reading, so each silent bar must be stated. "
            "If these are all rests in the source, upload the file again with this under 'Bars that "
            f"are rests': {silent}"
        )
    return ""


def _plain(text: str) -> str:
    return "".join(text.split()).lower()


def _bars(root, wanted) -> str:
    """The bars of each part that are `wanted`, as "cello: 3-5, 9; viola: 2"."""
    names = {s.get("id"): s.findtext("part-name") for s in root.findall("part-list/score-part")}
    out = []
    for part in root.findall("part"):
        runs: list[list[int]] = []
        for number, measure in enumerate(part.findall("measure"), 1):
            if wanted(measure):
                if runs and runs[-1][1] == number - 1:
                    runs[-1][1] = number
                else:
                    runs.append([number, number])
        if runs:
            spans = ", ".join(f"{a}-{b}" if b > a else str(a) for a, b in runs)
            out.append(f"{names.get(part.get('id')) or part.get('id')}: {spans}")
    return "; ".join(out)
