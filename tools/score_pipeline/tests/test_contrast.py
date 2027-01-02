"""Preparing a page never loses it, however little is on it."""

import numpy as np
import pytest

from conftest import one
from score_pipeline import pages

H, W = 1400, 1000


def made(paper, ink_value, share, noise, seed=0):
    """A page of horizontal strokes covering `share` of it, and where they are."""
    rng = np.random.default_rng(seed)
    strokes = np.zeros((H, W), bool)
    rows = max(1, round(share * H * W / 800 / 2))
    for top in np.linspace(100, H - 120, rows).astype(int):
        strokes[top : top + 2, 100:900] = True
    grey = np.where(strokes, float(ink_value), float(paper))
    if noise:
        grey += rng.normal(0, noise, grey.shape)
    return np.clip(np.rint(grey), 0, 255).astype(np.uint8), strokes


def prepared(grey):
    out = pages.stretch_faint(grey)
    return grey if out is None else out


@pytest.mark.parametrize("paper", [120, 150, 169, 200, 235, 255])
@pytest.mark.parametrize("share", [0.0005, 0.002, 0.0086, 0.012, 0.05, 0.15])
@pytest.mark.parametrize("noise", [0, 4])
def test_paper_stays_lighter_than_ink_and_contrast_never_falls(paper, share, noise):
    for ink_value in (0, paper // 3, paper - 60):
        grey, strokes = made(paper, ink_value, share, noise)
        out = prepared(grey)
        assert out[~strokes].mean() >= grey[~strokes].mean() - 0.5
        before = grey[~strokes].mean() - grey[strokes].mean()
        assert out[~strokes].mean() - out[strokes].mean() >= before - 0.5


@pytest.mark.parametrize("paper", [120, 169, 235, 255])
@pytest.mark.parametrize("noise", [0, 2, 4, 10])
def test_blank_paper_stays_blank(paper, noise):
    grey, _ = made(paper, paper, 0.001, noise)
    assert np.array_equal(prepared(grey), grey)


def test_faint_print_is_still_stretched():
    grey, strokes = made(200, 130, 0.05, 3)
    out = prepared(grey)
    assert out[strokes].mean() < 40 and out[~strokes].mean() > 235


def test_a_light_on_dark_page_is_left_alone():
    grey, _ = made(20, 230, 0.05, 3)
    assert np.array_equal(prepared(grey), grey)


@pytest.mark.parametrize("paper", [235, 255])
def test_a_page_with_one_system_keeps_its_paper(env, paper):
    grey, _ = made(paper, 20, 0.0, 0)
    for top in (300, 420):
        for line in range(5):
            grey[top + 12 * line : top + 12 * line + 2, 100:900] = 20
    for x in (100, 500, 898):
        grey[300 : 420 + 50, x : x + 2] = 20
    env.put("a.png", _png(grey))
    report = env.run()
    entry = one(report, "a.png")
    out = _prepared_image(env, entry)
    assert np.median(out) >= paper - 1 and (out < 100).mean() < 0.05


def _png(grey):
    import io

    from PIL import Image

    data = io.BytesIO()
    Image.fromarray(grey).save(data, "PNG")
    return data.getvalue()


def _prepared_image(env, entry):
    from PIL import Image

    folder = env.pipeline().object_dir(entry["sha"]) / "pages"
    (path,) = sorted(folder.glob("0001*.png"))
    return np.array(Image.open(path).convert("L"))
