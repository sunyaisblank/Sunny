import numpy as np
import pytest
from PIL import Image, ImageDraw

import fixtures as fx
from conftest import items, one
from score_pipeline import pages
from score_pipeline.config import Config


def examine(tmp_path, image):
    image.save(tmp_path / "doc.img", "PNG")
    return pages.examine(tmp_path, dict(kind="png", pages=1), 0, Config.load())


@pytest.mark.parametrize(
    "make,cls",
    [
        (fx.printed, "printed_music"),
        (fx.text, "text"),
        (fx.blank, "blank"),
        (lambda: fx.printed(lines=6), "other_notation"),
        (lambda: fx.printed(barlines=False), "other_notation"),
    ],
)
def test_page_classes(tmp_path, make, cls):
    _, parts = examine(tmp_path, make())
    assert [p["class"] for p, _ in parts] == [cls]


@pytest.mark.parametrize("turned", [90, 180, 270])
def test_rotation_is_found_and_undone(tmp_path, turned):
    upright = fx.printed()
    _, parts = examine(tmp_path, upright.rotate(-turned, expand=True))
    part, grey = parts[0]
    assert f"turned {(360 - turned) % 360} degrees clockwise" in part["steps"]
    assert part["class"] == "printed_music"
    # the recorded matrix leads back to the clef on the page as supplied
    w, h = part["size"]
    ys, xs = np.nonzero(grey[:, : w // 6] < 128)
    x, y = pages.back(part["to_original"], xs.mean(), ys.mean())
    supplied = np.array(upright.rotate(-turned, expand=True))
    patch = supplied[
        int(y * supplied.shape[0]) - 120 : int(y * supplied.shape[0]) + 120,
        int(x * supplied.shape[1]) - 120 : int(x * supplied.shape[1]) + 120,
    ]
    assert (patch < 128).any()
    left_edge = {90: ("y", 0), 180: ("x", 1), 270: ("y", 1)}[turned]
    value = dict(x=x, y=y)[left_edge[0]]
    assert abs(value - left_edge[1]) < 0.25


def test_two_page_spread_is_split_and_mapped_back(tmp_path):
    _, parts = examine(tmp_path, fx.spread())
    assert [p["half"] for p, _ in parts] == ["a", "b"]
    assert pages.back(parts[1][0]["to_original"], 0, 0)[0] == pytest.approx(0.5, abs=0.05)
    assert all(p["class"] == "printed_music" for p, _ in parts)


def test_skew_is_corrected_only_past_the_threshold(tmp_path):
    _, parts = examine(tmp_path, fx.printed().rotate(4, expand=True, fillcolor=255))
    assert any("levelled" in s for s in parts[0][0]["steps"])
    _, parts = examine(tmp_path, fx.printed().rotate(1, expand=True, fillcolor=255))
    assert not any("levelled" in s for s in parts[0][0]["steps"])


def test_scanner_edges_and_faint_print(tmp_path):
    im = fx.printed()
    faint = Image.fromarray((np.array(im) * 0.35 + 150).astype(np.uint8))
    ImageDraw.Draw(faint).rectangle([0, 0, 40, im.height], fill=0)
    _, parts = examine(tmp_path, faint)
    assert {"dark scanner edges cut off", "contrast stretched"} <= set(parts[0][0]["steps"])


def test_handwriting_is_not_read_and_reviewer_can_overrule(env, monkeypatch):
    monkeypatch.setattr(pages, "hand_probability", lambda f: 0.95)
    env.put("ms.pdf", fx.pdf_bytes(fx.printed()))
    report = env.run()
    f = one(report, "ms.pdf")
    assert f["outcome"] == "REVIEW" and "no reading is claimed" in f["reason"]
    assert env.engine.calls() == []
    env.pipeline().store.record(
        "page_class", "A Reviewer", sha=f["sha"], page=0, half="", **{"class": "printed_music"}
    )
    report = env.run()
    assert env.engine.calls() and items(report, "ms.pdf")[0]["kind"] == "scan"


def test_uncertain_hand_is_said(env, monkeypatch):
    monkeypatch.setattr(pages, "hand_probability", lambda f: 0.6)
    env.put("maybe.pdf", fx.pdf_bytes(fx.printed()))
    f = one(env.run(), "maybe.pdf")
    assert f["pages"][0]["cls"] == "uncertain_music"
    assert "may be handwritten" in f["pages"][0]["note"]


@pytest.mark.parametrize("make,outcome", [(fx.text, "REVIEW"), (fx.blank, "UNREADABLE")])
def test_files_without_music_are_not_silently_dropped(env, make, outcome):
    env.put("p.pdf", fx.pdf_bytes(make()))
    f = one(env.run(), "p.pdf")
    assert f["outcome"] == outcome and f["pages"][0]["disposition"].startswith("set aside")


def test_a_source_record_can_declare_handwriting(env):
    env.put("ms.pdf", fx.pdf_bytes(fx.printed()), dict(fx.RECORD, notation="handwritten"))
    f = one(env.run(), "ms.pdf")
    assert f["outcome"] == "REVIEW" and env.engine.calls() == []


def test_a_reviewer_can_turn_a_page_and_it_is_read_again(env):
    env.put("s.pdf", fx.pdf_bytes(fx.printed()))
    f = one(env.run(), "s.pdf")
    env.pipeline().store.record("turn", "A Reviewer", sha=f["sha"], page=0, degrees=180)
    f = one(env.run(), "s.pdf")
    assert "turned 180 degrees clockwise" in f["pages"][0]["steps"] and len(env.engine.calls()) == 2
    env.run()
    assert len(env.engine.calls()) == 2
