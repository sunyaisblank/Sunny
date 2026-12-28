"""Where one movement or work ends and the next begins, judged from the page itself.

A page is cut into systems; each system is scored as the start of something new from what is drawn
around it: an indented first system, a heavy closing barline just before, lettering where a tempo mark
stands, the top of a page, and a little from a heading and the space above. Bar numbers are not read.
A boundary always falls between systems.
"""

from __future__ import annotations

import cv2
import numpy as np

# Logistic weights of the start score, over `evidence`; fitted on 46 printed works with no weight
# allowed below zero.
WEIGHTS = dict(
    bias=-7.78,
    indent=4.03,
    final_before=2.07,
    heading=0.34,
    staves_change=0.0,
    room=0.22,
    tempo=1.83,
    page_top=1.94,
)
# Logistic weights of "these two staves belong to one system", over `pair`; fitted on 69 printed
# pages. See README for how often the grouping is right.
JOIN = dict(
    bias=-4.927,
    left=4.034,
    through=1.82,
    aligned=3.378,
    gap=-0.015,
    smaller=1.354,
    left_step=0.714,
    right_step=-0.106,
    brace=2.17,
)
UNEVEN = 1.0  # what an uneven grouping pays against an even one (natural log of the odds)
# Not sure enough to split anything by itself (see README): it only suggests.
ASK = 0.189  # at or above: shown to the reviewer as a possible boundary


def systems(ink, staves) -> list[dict]:
    """The page's systems, top to bottom. Positions are shares of the page."""
    if not staves:
        return []
    h, w = ink.shape
    groups, at = [], 0
    for size in sizes([_same_system(ink, staves, k) for k in range(len(staves) - 1)]):
        groups.append(staves[at : at + size])
        at += size
    out, previous_bottom = [], None
    page_space = float(np.median([s["space"] for s in staves]))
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
                final=_closing_barline(ink, group),
                heading=_heading(ink, previous_bottom, top, space, left, right),
                gap=None if gap is None else round(gap, 2),
            )
        )
        out[-1]["tempo"] = round(_tempo(ink, out[-1], page_space), 3)
        previous_bottom = bottom
    return out


def sizes(same: list[float]) -> list[int]:
    """Staves per system, from the chance that each pair of neighbouring staves belongs together.

    Music mostly keeps one system size down a page, so an uneven grouping has to be clearly better
    than every even one.
    """
    n = len(same) + 1
    p = np.clip(np.array(same, float), 1e-4, 1 - 1e-4)

    def fit(grouping):
        owner = [k for k, size in enumerate(grouping) for _ in range(size)]
        return float(sum(np.log(q if a == b else 1 - q) for q, a, b in zip(p, owner, owner[1:])))

    free = [1]
    for q in p:
        if q >= 0.5:
            free[-1] += 1
        else:
            free.append(1)
    best, value = free, fit(free) - (UNEVEN if len(set(free)) > 1 else 0.0)
    for size in range(1, n + 1):
        if n % size == 0 and fit([size] * (n // size)) > value:
            best, value = [size] * (n // size), fit([size] * (n // size))
    return best


def _same_system(ink, staves, k) -> float:
    z = JOIN["bias"] + sum(JOIN[name] * v for name, v in pair(ink, staves, k).items())
    return float(1 / (1 + np.exp(-z)))


def pair(ink, staves, k) -> dict:
    """What joins staff `k` to the one below it."""
    above, below = staves[k], staves[k + 1]
    space = (above["space"] + below["space"]) / 2
    y0, y1 = int(above["bottom"] + 2), int(below["top"] - 1)
    w = ink.shape[1]
    left = min(above["left"], below["left"])
    right = max(above["right"], below["right"])
    # the share of each column of the gap that is inked; widened so that a tilted stroke counts
    if y1 - y0 < 2:
        cover = np.ones(w)
    else:
        cover = (cv2.dilate(ink[y0:y1], np.ones((1, 3), np.uint8)) > 0).mean(axis=0)
    edge = cover[max(0, int(left - 2 * space)) : int(left + 2 * space)]
    before = cover[max(0, int(left - 4 * space)) : max(0, int(left - 0.4 * space))]
    inner = np.flatnonzero(cover[int(left + 3 * space) : min(w, int(right + space))] > 0.92)
    through = 1 + int((np.diff(inner) > space).sum()) if len(inner) else 0
    x, y = _barlines(ink, above), _barlines(ink, below)
    aligned = 0.0
    if len(x) and len(y):
        near = np.abs(x[:, None] - y[None, :]) < 0.7 * space
        aligned = 2 * min(near.any(1).sum(), near.any(0).sum()) / (len(x) + len(y))
    gap = (below["top"] - above["bottom"]) / space
    others = [
        (staves[j + 1]["top"] - staves[j]["bottom"]) / space
        for j in (k - 1, k + 1)
        if 0 <= j < len(staves) - 1
    ]
    smaller = float(np.clip((max(others) - gap) / max(1.0, gap), -1, 2)) if others else 0.0
    return dict(
        left=float(edge.max()) if edge.size else 0.0,
        through=min(through, 4) / 4,
        aligned=float(aligned),
        gap=min(float(gap), 15) / 10,
        smaller=smaller,
        left_step=min(abs(above["left"] - below["left"]) / space, 8) / 8,
        right_step=min(abs(above["right"] - below["right"]) / space, 8) / 8,
        brace=float(before.max()) if before.size else 0.0,
    )


def _barlines(ink, staff) -> np.ndarray:
    """Columns where a thin upright stroke covers the height of the staff."""
    band = ink[int(staff["top"]) : int(staff["bottom"]) + 1, staff["left"] : staff["right"]] > 0
    if band.shape[0] < 6:
        return np.array([])
    columns = np.flatnonzero(band.mean(axis=0) > 0.9)
    if not len(columns):
        return np.array([])
    space = staff["space"]
    runs = np.split(columns, np.flatnonzero(np.diff(columns) > 1) + 1)
    return np.array(
        [r.mean() + staff["left"] for r in runs if len(r) < 0.8 * space and r.mean() > 3 * space]
    )


def _closing_barline(ink, group) -> bool:
    """A thick upright stroke near the right end of at least half the staves of a system."""
    votes = 0
    for staff in group:
        space = staff["space"]
        x0, x1 = max(0, int(staff["right"] - 4 * space)), int(staff["right"] + 1.5 * space)
        band = ink[int(staff["top"]) : int(staff["bottom"]) + 1, x0:x1]
        if not band.size:
            continue
        # widened by a column each way, so a slightly slanted stroke still covers the height
        share = (cv2.dilate(band, np.ones((1, 3), np.uint8)) > 0).mean(axis=0)
        columns = np.flatnonzero(share > 0.85)
        if len(columns):
            runs = np.split(columns, np.flatnonzero(np.diff(columns) > 1) + 1)
            # less the two columns the widening added
            votes += any(0.55 * space <= len(r) - 2 <= 1.4 * space for r in runs)
    return votes >= 0.5 * len(group)


def _tempo(ink, system, space) -> float:
    """Lettering just above the left part of a system, where a tempo mark or movement title stands
    (0 none, 1 eight letters or more)."""
    h, w = ink.shape
    top, left = int(system["top"] * h), int(system["left"] * w)
    band = ink[
        max(0, int(top - 4.5 * space)) : max(0, int(top - 0.7 * space)),
        max(0, left - int(2 * space)) : left + int(22 * space),
    ]
    if band.size == 0:
        return 0.0
    _, _, stats, _ = cv2.connectedComponentsWithStats((band > 0).astype(np.uint8), connectivity=8)
    letters = sum(
        1
        for _, _, bw, bh, area in stats[1:]
        if 0.5 * space <= bh <= 2.8 * space and bw <= 4 * space and area > 0.15 * space * space
    )
    return min(letters / 8, 1.0)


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


def evidence(system, previous, lefts, gaps, page_top) -> dict:
    """What speaks for a new start at `system`. `previous` is the system before it, on any page;
    `page_top` says that `system` is the first on its page."""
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
        tempo=system.get("tempo", 0.0),
        page_top=float(page_top),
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
        out[(key, n)] = score(evidence(system, previous, lefts, gaps, n == 0))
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
