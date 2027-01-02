"""Stages 2 and 3: what each page is, and how to turn it upright, split, straighten and crop it.

Every geometric step is kept as a 3x3 matrix from prepared-image pixels back to the original page
(both axes 0..1), so that a bar can be shown on the page it came from.

Heuristics only. A scanned page classed as music is never accepted without review, and a page classed
as anything else is still listed for the reviewer, who can overrule the class.
"""

from __future__ import annotations

import io
from pathlib import Path

import cv2
import numpy as np
import pikepdf
import pypdfium2 as pdfium
from PIL import Image

from . import movements, page_model

MUSIC = ("printed_music", "uncertain_music")
CLASSES = MUSIC + ("handwritten", "other_notation", "text", "blank")

# Thresholds of the classifier. Set on the tuning pages only; see README.
T = dict(
    blank_ink=0.0025,  # share of dark pixels below which a page holds nothing
    line_cover=0.45,  # share of a strip a row of line pixels must cover to be a staff line
    music_staves=1,  # five-line staves that make a page a music page
    barless=0.6,  # barlines per staff below this: older notation or unbarred
    hand_score=0.9,  # score of handwriting at or above this: handwritten, not read
    hand_doubt=0.4,  # ... at or above this: read, but say it may be handwriting
)
# Logistic model of handwriting over measured features, fitted on the tuning pages. It is weak: it cannot
# tell a worn engraving from a neat hand. See README for the measured confusion.
HAND_WEIGHTS = dict(
    bias=7.429,
    thick_spread=-16.362,
    gap_spread=6.838,
    head_area_spread=-5.957,
    head_shape_spread=3.92,
    stem_slant=-6.613,
    line_wobble=35.904,
)


# ------------------------------------------------------------------ loading pages
def page_count(folder: Path, info: dict) -> int:
    return info.get("pages", 0)


def render(folder: Path, info: dict, index: int, width: int) -> tuple[np.ndarray, dict]:
    """The page as a grey image with its shorter side `width` pixels, and facts about the source."""
    if info["kind"] == "pdf":
        doc = pdfium.PdfDocument(str(folder / "doc.pdf"))
        try:
            page = doc[index]
            w, h = page.get_size()
            scale = min(width / min(w, h), (80_000_000 / (w * h)) ** 0.5)
            grey = np.array(page.render(scale=scale).to_pil().convert("L"))
            return grey, _pdf_facts(page, pdfium)
        finally:
            doc.close()
    with Image.open(folder / "doc.img") as im:
        im.seek(index)
        dpi = im.info.get("dpi", (0, 0))[0]
        facts = dict(
            vector=False, dpi=round(float(dpi)) if dpi else None, pixels=[im.width, im.height]
        )
        grey_im = im.convert("RGBA")
        backed = Image.new("RGBA", grey_im.size, "white")
        backed.alpha_composite(grey_im)
        grey_im = backed.convert("L")
    scale = min(1.0 if min(grey_im.size) <= width else width / min(grey_im.size), 1.0)
    if scale < 1:
        grey_im = grey_im.resize(
            (round(grey_im.width * scale), round(grey_im.height * scale)), Image.LANCZOS
        )
    return np.array(grey_im), facts


def _pdf_facts(page, pdfium_module) -> dict:
    """Vector or scan, and the scan's resolution where there is one."""
    w, h = page.get_size()
    best, dpi, pixels = 0.0, None, None
    for obj in page.get_objects(filter=[pdfium_module.raw.FPDF_PAGEOBJ_IMAGE], max_depth=3):
        try:
            left, bottom, right, top = obj.get_bounds()
            pw, ph = obj.get_px_size()
        except (pdfium_module.PdfiumError, AttributeError):
            continue
        cover = abs((right - left) * (top - bottom)) / (w * h)
        if cover > best:
            best, pixels = cover, [pw, ph]
            dpi = (
                round(max(pw, ph) / (max(abs(right - left), abs(top - bottom)) / 72))
                if right != left
                else None
            )
    raster = best >= 0.5
    return dict(vector=not raster, dpi=dpi if raster else None, pixels=pixels if raster else None)


def single_page_pdf(folder: Path, index: int, target: Path):
    with pikepdf.open(folder / "doc.pdf") as src, pikepdf.new() as out:
        out.pages.append(src.pages[index])
        buf = io.BytesIO()
        out.save(buf, deterministic_id=True)
    target.write_bytes(buf.getvalue())


# ------------------------------------------------------------------ staff detection
def binary(grey: np.ndarray) -> np.ndarray:
    """Ink = 255. Judged against the paper around each point, so faint lines on stained or unevenly
    lit paper are kept."""
    blurred = cv2.GaussianBlur(grey, (3, 3), 0)
    block = (min(grey.shape) // 40) | 1
    ink = cv2.adaptiveThreshold(
        blurred, 255, cv2.ADAPTIVE_THRESH_MEAN_C, cv2.THRESH_BINARY_INV, max(15, block), 12
    )
    # solid areas wider than the window would otherwise be hollow
    solid = (blurred < min(90, float(np.percentile(grey, 90)) * 0.35)).astype(np.uint8) * 255
    return cv2.bitwise_or(ink, solid)


def skew_angle(ink: np.ndarray, limit: float = 6.0) -> float:
    """Degrees to turn the image (anticlockwise) to level its horizontal lines."""
    scale = 800 / max(ink.shape)
    small = (
        cv2.resize(ink, None, fx=scale, fy=scale, interpolation=cv2.INTER_AREA)
        if scale < 1
        else ink
    )
    h, w = small.shape
    lines = cv2.morphologyEx(small, cv2.MORPH_OPEN, np.ones((1, 9), np.uint8))

    def sharpness(a):
        m = cv2.getRotationMatrix2D((w / 2, h / 2), a, 1)
        rows = cv2.warpAffine(lines, m, (w, h)).sum(axis=1, dtype=np.float64)
        return float((rows**2).sum())

    best = max(np.arange(-limit, limit + 0.01, 0.5), key=sharpness)
    best = max(np.arange(best - 0.4, best + 0.41, 0.1), key=sharpness)
    return round(float(best), 1) if sharpness(best) > sharpness(0.0) * 1.02 else 0.0


def turn(img: np.ndarray, degrees: float, fill: int = 0) -> tuple[np.ndarray, np.ndarray]:
    """Turned image with all corners kept, and the matrix from new pixels to old."""
    h, w = img.shape
    m = cv2.getRotationMatrix2D((w / 2, h / 2), degrees, 1)
    cos, sin = abs(m[0, 0]), abs(m[0, 1])
    nw, nh = int(round(h * sin + w * cos)), int(round(h * cos + w * sin))
    m[0, 2] += nw / 2 - w / 2
    m[1, 2] += nh / 2 - h / 2
    out = cv2.warpAffine(img, m, (nw, nh), flags=cv2.INTER_LINEAR, borderValue=fill)
    return out, np.linalg.inv(np.vstack([m, [0, 0, 1]]))


def find_staves(ink: np.ndarray) -> list[dict]:
    """Groups of evenly spaced long horizontal lines: {lines, top, bottom, left, right, space}."""
    h, w = ink.shape
    lines = cv2.morphologyEx(ink, cv2.MORPH_OPEN, np.ones((1, max(15, w // 45)), np.uint8))
    lines = cv2.dilate(lines, np.ones((2, 1), np.uint8))
    n_strips = 8
    edges = np.linspace(0, w, n_strips + 1).astype(int)
    groups = []
    for s in range(n_strips):
        strip = lines[:, edges[s] : edges[s + 1]]
        cover = (strip > 0).mean(axis=1)
        rows = np.flatnonzero(cover >= T["line_cover"])
        centres = []
        for run in np.split(rows, np.flatnonzero(np.diff(rows) > 1) + 1) if len(rows) else []:
            if len(run) <= max(12, h // 150):
                centres.append(float(run.mean()))
        i = 0
        while i < len(centres):
            j = i + 1
            gaps = []
            while j < len(centres):
                gap = centres[j] - centres[j - 1]
                if not 0.0025 * w < gap < 0.03 * w:
                    break
                if gaps and not 0.7 < gap / np.median(gaps) < 1.4:
                    break
                gaps.append(gap)
                j += 1
            if j - i >= 4:
                groups.append(
                    dict(
                        strip=s,
                        lines=j - i,
                        top=centres[i],
                        bottom=centres[j - 1],
                        space=float(np.median(gaps)),
                    )
                )
            i = j
    # one staff is seen in several strips
    staves: list[dict] = []
    for g in sorted(groups, key=lambda g: (g["top"], g["strip"])):
        for st in staves:
            last = st["seen"][-1]
            near = (
                abs((g["top"] + g["bottom"]) - (last["top"] + last["bottom"])) / 2
                < 2.0 * g["space"]
            )
            if near and g["strip"] not in [x["strip"] for x in st["seen"]]:
                st["seen"].append(g)
                break
        else:
            staves.append(dict(seen=[g]))
    out = []
    for st in staves:
        seen = st["seen"]
        if len(seen) < 2:
            continue
        counts = [g["lines"] for g in seen]
        top = float(np.median([g["top"] for g in seen]))
        bottom = float(np.median([g["bottom"] for g in seen]))
        space = float(np.median([g["space"] for g in seen]))
        strips = [g["strip"] for g in seen]
        out.append(
            dict(
                lines=int(np.bincount(counts).argmax()),
                most=max(counts),
                top=top,
                bottom=bottom,
                space=space,
                left=int(edges[min(strips)]),
                right=int(edges[max(strips) + 1]),
            )
        )
    for st in out:
        # exact ends, from the columns that carry line pixels in the staff's band
        band = lines[max(0, int(st["top"] - 2)) : int(st["bottom"] + 3)]
        cols = np.flatnonzero((band > 0).sum(axis=0) >= 2)
        if len(cols):
            st["left"], st["right"] = int(cols[0]), int(cols[-1])
    return sorted(out, key=lambda s: s["top"])


def grouping_staves(ink: np.ndarray, grey: np.ndarray) -> list[dict]:
    """Staves for grouping into systems. Faint printed lines are lost by `binary`, so a second look
    takes any thin dark line; it is used when it finds more staves. Page classes do not use it."""
    staves = find_staves(ink)
    hat = cv2.morphologyEx(
        cv2.GaussianBlur(grey, (3, 1), 0), cv2.MORPH_BLACKHAT, np.ones((9, 1), np.uint8)
    )
    faint = find_staves((hat > 14).astype(np.uint8) * 255)
    return faint if len(faint) > len(staves) else staves


def five_line(staves) -> int:
    return sum(1 for s in staves if s["lines"] == 5 or (s["most"] == 5 and s["lines"] == 4))


def barlines_per_staff(ink, staves) -> float:
    """Thin upright strokes that run exactly the height of a staff or beyond it."""
    counts = []
    for s in staves:
        top, bottom = int(s["top"]), int(s["bottom"]) + 1
        band = ink[top:bottom, s["left"] : s["right"]]
        if band.shape[0] < 8 or band.shape[1] < 40:
            continue
        cols = (band > 0).mean(axis=0) > 0.93
        runs = np.split(np.flatnonzero(cols), np.flatnonzero(np.diff(np.flatnonzero(cols)) > 1) + 1)
        xs = [r for r in runs if len(r) and len(r) < s["space"] * 0.8]
        end = band.shape[1]
        counts.append(sum(1 for r in xs if s["space"] * 3 < r.mean() < end + 1))
    return float(np.median(counts)) if counts else 0.0


def features(ink, staves) -> dict:
    """What tends to differ between engraving and a pen: the regularity of repeated shapes."""
    if not staves:
        return {}
    space = float(np.median([s["space"] for s in staves]))
    h, w = ink.shape
    lines = cv2.morphologyEx(ink, cv2.MORPH_OPEN, np.ones((1, max(15, w // 45)), np.uint8))
    thick, gaps, wobble = [], [], []
    for s in staves:
        xs = np.linspace(s["left"], s["right"], 40).astype(int)[2:-2]
        tops = []
        for x in xs:
            col = lines[max(0, int(s["top"] - space)) : int(s["bottom"] + space), x] > 0
            rows = np.flatnonzero(col)
            if not len(rows):
                continue
            runs = np.split(rows, np.flatnonzero(np.diff(rows) > 1) + 1)
            if len(runs) != 5:
                continue
            thick.extend(len(r) for r in runs)
            gaps.extend(np.diff([r.mean() for r in runs]) / s["space"])
            tops.append((x, runs[0].mean()))
        if len(tops) > 8:
            x, y = np.array(tops).T
            wobble.append(float(np.std(y - np.polyval(np.polyfit(x, y, 1), x)) / space))
    # staff lines removed, then solid blobs the size of a notehead
    cleaned = cv2.subtract(ink, lines)
    cleaned = cv2.morphologyEx(cleaned, cv2.MORPH_CLOSE, np.ones((3, 1), np.uint8))
    k = max(3, int(space * 0.55)) | 1
    solid = cv2.morphologyEx(
        cleaned, cv2.MORPH_OPEN, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (k, k))
    )
    n, labels, stats, _ = cv2.connectedComponentsWithStats(solid)
    areas, shapes = [], []
    for i in range(1, n):
        x, y, bw, bh, area = stats[i]
        if not (0.5 * space < bh < 1.5 * space and 0.7 * space < bw < 2.2 * space):
            continue
        if not any(st["top"] - 3 * space < y + bh / 2 < st["bottom"] + 3 * space for st in staves):
            continue
        areas.append(area / space**2)
        shapes.append(bw / bh)
    stems = cv2.morphologyEx(
        cleaned, cv2.MORPH_OPEN, np.ones((max(3, int(space * 1.6)), 1), np.uint8)
    )
    loose = cv2.morphologyEx(
        cleaned,
        cv2.MORPH_OPEN,
        cv2.getStructuringElement(cv2.MORPH_RECT, (1, max(3, int(space * 0.6)))),
    )
    slant = 1.0 - float((stems > 0).sum()) / max(1.0, float((loose > 0).sum()))

    def spread(v):
        v = np.asarray(v, float)
        if len(v) < 6:
            return 0.0
        q1, q2, q3 = np.percentile(v, [25, 50, 75])
        return float((q3 - q1) / q2) if q2 else 0.0

    return dict(
        thick_spread=round(float(np.std(thick) / np.mean(thick)), 4) if thick else 0.0,
        gap_spread=round(float(np.std(gaps)), 4) if len(gaps) else 0.0,
        head_area_spread=round(spread(areas), 4),
        head_shape_spread=round(spread(shapes), 4),
        stem_slant=round(slant, 4),
        line_wobble=round(float(np.median(wobble)), 4) if wobble else 0.0,
    )


def hand_probability(f: dict) -> float:
    z = HAND_WEIGHTS["bias"] + sum(
        HAND_WEIGHTS[k] * f.get(k, 0.0) for k in HAND_WEIGHTS if k != "bias"
    )
    return float(1 / (1 + np.exp(-max(-30.0, min(30.0, z)))))


# ------------------------------------------------------------------ orientation and spreads
def upright_vote(ink, staves) -> float:
    """Positive when the dense signs (clef, key) sit at the left ends of the staves, negative at the right."""
    votes = []
    for s in staves:
        sp = s["space"]
        top, bottom = max(0, int(s["top"] - sp)), int(s["bottom"] + sp) + 1
        length = s["right"] - s["left"]
        if length < 20 * sp:
            continue
        band = ink[top:bottom]
        line = cv2.morphologyEx(band, cv2.MORPH_OPEN, np.ones((1, max(15, int(6 * sp))), np.uint8))
        signs = cv2.subtract(band, line)
        left = (signs[:, int(s["left"] + 0.4 * sp) : int(s["left"] + 4.5 * sp)] > 0).mean()
        right = (signs[:, int(s["right"] - 4.5 * sp) : int(s["right"] - 0.4 * sp)] > 0).mean()
        if left + right > 0:
            votes.append((left - right) / (left + right))
    return float(np.mean(votes)) if votes else 0.0


def orientation(ink) -> tuple[int, bool]:
    """Degrees to turn clockwise (0, 90, 180, 270) and whether that is uncertain."""
    level = five_line(find_staves(turn(ink, skew_angle(ink))[0]))
    side_ink = np.rot90(ink, -1).copy()
    side = five_line(find_staves(turn(side_ink, skew_angle(side_ink))[0]))
    if level == 0 and side == 0:
        return 0, False
    sideways = side > level
    work = side_ink if sideways else ink
    work = turn(work, skew_angle(work))[0]
    staves = find_staves(work)
    vote = upright_vote(work, staves)
    # a page supplied upright is usually upright: it takes clearer evidence to turn it over than to leave it,
    # while a sideways page has no such presumption
    flipped = vote < (0.0 if sideways else -0.1)
    degrees = (90 if sideways else 0) + (180 if flipped else 0)
    unsure = abs(vote) < 0.05 if sideways else -0.15 < vote < 0.04
    unsure = unsure or (min(level, side) > 0 and max(level, side) < 2 * min(level, side))
    return degrees % 360, unsure


def spread_gutter(ink) -> int | None:
    """The column that divides two facing pages, if the image holds two."""
    h, w = ink.shape
    if w < 1.15 * h:
        return None
    lines = cv2.morphologyEx(ink, cv2.MORPH_OPEN, np.ones((1, max(15, w // 45)), np.uint8))
    lo, hi = int(w * 0.4), int(w * 0.6)
    empty = (lines[:, lo:hi] > 0).sum(axis=0) <= max(2, h // 400)
    cols = np.flatnonzero(empty)
    if not len(cols):
        return None
    run = max(np.split(cols, np.flatnonzero(np.diff(cols) > 1) + 1), key=len)
    if len(run) < w * 0.012:
        return None
    gutter = lo + int(run.mean())
    left, right = ink[:, :gutter], ink[:, gutter:]
    # both halves must hold something of their own
    if min((left > 0).mean(), (right > 0).mean()) < T["blank_ink"]:
        return None
    return gutter


def content_box(ink) -> tuple[int, int, int, int]:
    """Without the dark bands a scanner leaves at the edges, and without wide white margins."""
    h, w = ink.shape
    dark_rows, dark_cols = (ink > 0).mean(axis=1), (ink > 0).mean(axis=0)
    top, bottom, left, right = 0, h, 0, w
    while top < h * 0.15 and dark_rows[top] > 0.7:
        top += 1
    while bottom > h * 0.85 and dark_rows[bottom - 1] > 0.7:
        bottom -= 1
    while left < w * 0.15 and dark_cols[left] > 0.7:
        left += 1
    while right > w * 0.85 and dark_cols[right - 1] > 0.7:
        right -= 1
    return left, top, right, bottom


def stretch_faint(grey: np.ndarray) -> np.ndarray | None:
    """The page with its contrast stretched if its print is faint against its paper, else None.

    Paper is taken from the bulk of the page and ink only from pixels clearly darker than the paper
    and its noise, so that a page with little on it is not judged by its paper alone. Paper is never
    made darker.
    """
    black, lower, middle, white = (float(v) for v in np.percentile(grey, [1, 25, 50, 90]))
    # the spread below the middle: paper at full white is cut off above it
    noise = (middle - lower) / 0.674
    margin = float(np.clip(4 * noise, 12, 48))
    dark = grey[grey < middle - margin]
    if dark.size < 0.0002 * grey.size:
        return None  # too little ink to judge: leave the page alone
    if black >= middle - margin:  # less than 1% ink: the darkest hundredth is still paper
        black = float(np.percentile(dark, 25))
    if white - black < margin or not (white - black < 110 or white < 170):
        return None
    out = np.clip((grey.astype(float) - black) * 255 / (white - black), 0, 255).astype(np.uint8)
    paper = grey >= max(middle - margin, (black + white) / 2)
    out[paper] = np.maximum(out[paper], grey[paper])
    return out


# ------------------------------------------------------------------ one page
def analyse(ink) -> dict:
    """Class of an upright, single page."""
    share = float((ink > 0).mean())
    angle = skew_angle(ink)
    level = turn(ink, angle)[0] if angle else ink
    staves = find_staves(level)
    five = five_line(staves)
    six = sum(1 for s in staves if s["lines"] == 6)
    four = sum(1 for s in staves if s["lines"] == 4 and s["most"] == 4)
    bars = barlines_per_staff(level, staves)
    f = features(level, staves)
    out = dict(
        ink=round(share, 4),
        skew=angle,
        staves=len(staves),
        five_line_staves=five,
        barlines_per_staff=round(bars, 2),
        features=f,
        reasons=[],
    )
    if share < T["blank_ink"] and not staves:
        out["class"] = "blank"
        return out
    if len(staves) == 0:
        out["class"] = "text"
        return out
    if six >= max(2, five) or four >= max(3, 2 * five):
        out["class"] = "other_notation"
        out["reasons"].append("staves of four or six lines: chant or tablature suspected")
    elif five < T["music_staves"]:
        out["class"] = "uncertain_music"
        out["reasons"].append("lines that may be staves, but no clear five-line staff")
    elif five >= 3 and bars < T["barless"]:
        out["class"] = "other_notation"
        out["reasons"].append("staves without barlines: older notation suspected")
    else:
        p = hand_probability(f)
        out["hand_probability"] = round(p, 3)
        if p >= T["hand_score"]:
            out["class"] = "handwritten"
            out["reasons"].append("the staves and signs are as irregular as handwriting")
        elif p >= T["hand_doubt"]:
            out["class"] = "uncertain_music"
            out["reasons"].append(
                "may be handwritten: print and handwriting cannot be told apart reliably"
            )
        else:
            out["class"] = "printed_music"
    return out


def _model_turn(model, grey, ink) -> tuple[int, bool]:
    """Which turn to take when there is a model as well as the rule, and whether it is doubtful.

    Both are always asked. The rule's turn is taken unless the rule is in doubt and the model is sure:
    turning an upright page loses everything on it, and the model's unsure answers are often wrong.
    Without five-line staves the rule has seen nothing, and only a sure model turns the page.
    The page is flagged when the two differ, or when neither is sure.
    """
    turned, model_unsure = model.orientation(grey)
    rule, rule_unsure = orientation(ink)
    if not (rule or five_line(find_staves(turn(ink, skew_angle(ink))[0]))):
        return (0, True) if model_unsure else (turned, False)
    degrees = turned if rule_unsure and not model_unsure else rule
    return degrees, turned != rule or (rule_unsure and model_unsure)


def _judge(model, grey, result: dict):
    """Let the trained model decide the class; the rules' measurements stay for the record."""
    by_rule = result["class"]
    result["class"], result["model"] = model.judge(grey)
    result["rule_class"] = by_rule
    result["reasons"] = []
    if result["class"] == "other_notation":
        if by_rule == "handwritten":
            result["class"] = "handwritten"
        result["reasons"].append("the page model finds handwriting or older notation")
    elif result["class"] == "uncertain_music":
        result["reasons"].append("the page model is not sure what kind of page this is")


def examine(
    folder: Path, info: dict, index: int, cfg, forced: int | None = None
) -> tuple[dict, list[dict]]:
    """A source page -> its facts and the one or two printed pages it holds, each with a prepared image."""
    grey, facts = render(folder, info, index, cfg["render_width"])
    h, w = grey.shape
    to_original = np.diag([1 / w, 1 / h, 1.0])
    ink = binary(grey)
    steps, flags = [], []
    paper = float(np.percentile(grey, 90))

    model = page_model.load(cfg["page_model"]) if cfg["page_model"] else None
    if forced is not None:
        degrees, unsure = forced % 360, False
    elif model:
        degrees, unsure = _model_turn(model, grey, ink)
    else:
        degrees, unsure = orientation(ink)
    if degrees:
        k = degrees // 90
        grey, ink = np.rot90(grey, -k).copy(), np.rot90(ink, -k).copy()
        centre = (w / 2, h / 2)
        m = np.eye(3)
        nh, nw = grey.shape
        # pixels of the turned image -> pixels before turning
        a = np.radians(degrees)
        rot = np.array([[np.cos(a), np.sin(a), 0], [-np.sin(a), np.cos(a), 0], [0, 0, 1]])
        m = _shift(*centre) @ np.round(rot, 12) @ _shift(-nw / 2, -nh / 2)
        to_original = to_original @ m
        steps.append(f"turned {degrees} degrees clockwise")
    if unsure:
        flags.append("which way up the page goes is uncertain")

    halves = [("", ink, grey, to_original)]
    gutter = spread_gutter(ink)
    if gutter:
        halves = [
            ("a", ink[:, :gutter], grey[:, :gutter], to_original),
            ("b", ink[:, gutter:], grey[:, gutter:], to_original @ _shift(gutter, 0)),
        ]
        steps.append(f"two facing pages split at {gutter / ink.shape[1]:.2f} of the width")

    parts = []
    for half, part_ink, part_grey, matrix in halves:
        x0, y0, x1, y1 = content_box(part_ink)
        changed = bool(steps)
        did = list(steps)
        if (x1 - x0, y1 - y0) != (part_ink.shape[1], part_ink.shape[0]):
            part_ink, part_grey = part_ink[y0:y1, x0:x1], part_grey[y0:y1, x0:x1]
            matrix = matrix @ _shift(x0, y0)
            did.append("dark scanner edges cut off")
            changed = True
        result = analyse(part_ink)
        if model:
            _judge(model, part_grey, result)
        if abs(result["skew"]) >= cfg["deskew_min_degrees"]:
            part_grey, inverse = turn(part_grey, result["skew"], fill=int(paper))
            matrix = matrix @ inverse
            did.append(f"levelled by {result['skew']} degrees")
            changed = True
        stretched = None if result["class"] == "blank" else stretch_faint(part_grey)
        if stretched is not None:
            part_grey = stretched
            did.append("contrast stretched")
            changed = True
        result.update(
            half=half,
            steps=did,
            changed=changed,
            flags=list(flags),
            to_original=[[round(float(v), 10) for v in row] for row in matrix],
            size=[int(part_grey.shape[1]), int(part_grey.shape[0])],
        )
        result["systems_hint"] = [
            [round(s["top"] / part_ink.shape[0], 4), round(s["bottom"] / part_ink.shape[0], 4)]
            for s in find_staves(part_ink)
        ]
        final = binary(part_grey) if abs(result["skew"]) >= cfg["deskew_min_degrees"] else part_ink
        level, upright = final, part_grey
        if result["skew"] and abs(result["skew"]) < cfg["deskew_min_degrees"]:
            # too little to re-render the page, enough to break long lines: level a copy
            level = turn(final, result["skew"])[0]
            upright = turn(part_grey, result["skew"], fill=int(paper))[0]
        result["systems"] = movements.systems(level, grouping_staves(level, upright))
        # shares of the levelled copy, which is a little taller, back to shares of the page
        stretch = level.shape[0] / final.shape[0]
        for system in result["systems"]:
            for edge in ("top", "bottom"):
                system[edge] = round(0.5 + (system[edge] - 0.5) * stretch, 4)
        parts.append((result, part_grey))
    source = dict(index=index, **facts)
    if not facts["vector"] and facts.get("dpi") and facts["dpi"] < 200:
        source["warning"] = f"scan of only {facts['dpi']} dpi"
    return source, parts


def _shift(x, y):
    return np.array([[1, 0, x], [0, 1, y], [0, 0, 1]], float)


def back(to_original, x, y) -> tuple[float, float]:
    """A pixel of the prepared image -> a point of the original page, both axes 0..1."""
    p = np.asarray(to_original) @ np.array([x, y, 1.0])
    return float(p[0]), float(p[1])
