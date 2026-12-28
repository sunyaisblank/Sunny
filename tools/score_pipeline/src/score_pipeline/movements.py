"""Where one movement or work ends and the next begins, judged from the page itself.

A page is cut into systems; each system is scored as the start of something new from what is drawn
around it: an indented first system, a final barline just before, a heading in the space above and a
change in the number of staves. Bar numbers are not read. A boundary always falls between systems.
"""

from __future__ import annotations

import cv2
import numpy as np

# Logistic weights of the start score, over `evidence`.
WEIGHTS = dict(bias=-4.0, indent=3.2, final_before=2.6, heading=1.6, staves_change=1.8, room=0.6)
# The score is too weak to split anything by itself (see README): it only suggests.
ASK = 0.5  # at or above: shown to the reviewer as a possible boundary


def systems(ink, staves) -> list[dict]:
    """Staves joined by a stroke at their left ends form one system. Positions are shares of the page."""
    if not staves:
        return []
    h, w = ink.shape
    groups = [[staves[0]]]
    for above, below in zip(staves, staves[1:]):
        if _joined(ink, above, below):
            groups[-1].append(below)
        else:
            groups.append([below])
    out, previous_bottom = [], None
    for group in groups:
        space = float(np.median([s["space"] for s in group]))
        top, bottom = group[0]["top"], group[-1]["bottom"]
        left = float(np.median([s["left"] for s in group]))
        right = float(np.median([s["right"] for s in group]))
        gap = None if previous_bottom is None else (top - previous_bottom) / space
        out.append(
            dict(
                top=round(top / h, 4),
                bottom=round(bottom / h, 4),
                left=round(left / w, 4),
                right=round(right / w, 4),
                staves=len(group),
                final=_heavy_end(ink, group[0]),
                heading=_heading(ink, previous_bottom, top, space, left, right),
                gap=None if gap is None else round(gap, 2),
            )
        )
        previous_bottom = bottom
    return out


def _joined(ink, above, below) -> bool:
    space = (above["space"] + below["space"]) / 2
    y0, y1 = int(above["bottom"] + 1), int(below["top"])
    if y1 - y0 < 2:
        return True
    left = min(above["left"], below["left"])
    x0, x1 = max(0, int(left - 2 * space)), int(left + 2 * space)
    band = ink[y0:y1, x0:x1]
    if not band.size:
        return False
    # a slightly tilted stroke crosses columns, so widen it before looking down the columns
    band = cv2.dilate(band, np.ones((1, 3), np.uint8))
    return bool(((band > 0).mean(axis=0) > 0.93).any())


def _heavy_end(ink, staff) -> bool:
    """A thick upright stroke at the right end of the staff, as a final or repeat barline has."""
    space = staff["space"]
    x0, x1 = max(0, int(staff["right"] - 2.5 * space)), int(staff["right"] + space)
    band = ink[int(staff["top"]) : int(staff["bottom"]) + 1, x0:x1]
    if not band.size:
        return False
    columns = np.flatnonzero((band > 0).mean(axis=0) > 0.9)
    if not len(columns):
        return False
    runs = np.split(columns, np.flatnonzero(np.diff(columns) > 1) + 1)
    return any(0.35 * space <= len(r) <= 1.2 * space for r in runs)


def _heading(ink, previous_bottom, top, space, left, right) -> float:
    """How much lettering stands well clear of the staves above a system (0 none, 1 a full line)."""
    y1 = int(top - 2.5 * space)
    y0 = int(previous_bottom + 3.5 * space) if previous_bottom is not None else int(top - 9 * space)
    y0 = max(0, y0)
    if y1 - y0 < space:
        return 0.0
    band = ink[y0:y1, int(left) : int(right)]
    if not band.size:
        return 0.0
    _, _, stats, _ = cv2.connectedComponentsWithStats(band)
    widths = sum(
        int(bw)
        for _, _, bw, bh, area in stats[1:]
        if 0.6 * space <= bh <= 3 * space and bw <= 3 * space and area > 0.15 * space * space
    )
    return round(min(1.0, widths / (10 * space)), 3)


def evidence(system, previous, lefts, gaps) -> dict:
    """What speaks for a new start at `system`. `previous` is the system before it, on any page."""
    indent = max(0.0, system["left"] - min(lefts)) if lefts else 0.0
    room = 0.0
    if system["gap"] is not None and gaps:
        room = max(0.0, min(2.0, system["gap"] / max(1e-6, float(np.median(gaps))) - 1.0))
    return dict(
        indent=min(1.0, indent / 0.06),
        final_before=float(bool(previous and previous["final"])),
        heading=system["heading"],
        staves_change=float(bool(previous and previous["staves"] != system["staves"])),
        room=room,
    )


def score(found: dict, weights=None) -> float:
    weights = weights or WEIGHTS
    z = weights["bias"] + sum(weights[k] * found[k] for k in found)
    return float(1 / (1 + np.exp(-z)))


def starts(pages: list[tuple]) -> dict:
    """pages: [(key, systems)] of the music pages of one file in order.

    Returns {(key, system number): score} for every system but the very first, which starts whatever
    the file holds.
    """
    every = [(key, n, s, page) for key, page in pages for n, s in enumerate(page)]
    out = {}
    for at in range(1, len(every)):
        key, n, system, page = every[at]
        previous = every[at - 1][2]
        lefts = [s["left"] for s in page]
        if len(lefts) < 2:
            lefts = [s["left"] for _, _, s, _ in every]
        gaps = [s["gap"] for s in page if s["gap"] is not None]
        out[(key, n)] = round(score(evidence(system, previous, lefts, gaps)), 3)
    return out


def segments(count: int, cuts) -> list[tuple[int, int]]:
    """A page of `count` systems cut before each system named: [(first, past the last)]."""
    marks = [0, *sorted(c for c in set(cuts) if 0 < c < count), count]
    return list(zip(marks, marks[1:]))


def crop(grey, page_systems, first: int, past: int):
    """The part of the page image that holds systems first..past-1, and its offset from the top."""
    h = grey.shape[0]
    y0 = 0
    if first:
        y0 = int(h * (page_systems[first - 1]["bottom"] + page_systems[first]["top"]) / 2)
    y1 = h
    if past < len(page_systems):
        y1 = int(h * (page_systems[past - 1]["bottom"] + page_systems[past]["top"]) / 2)
    return grey[y0:y1], y0
