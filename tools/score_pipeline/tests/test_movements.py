"""Likely movement starts are suggested; only a reviewer (or the source record) splits a score."""

import json

import numpy as np
from PIL import ImageDraw

import fixtures as fx
from conftest import items, one
from score_pipeline import movements, pages
from score_pipeline.review import Review


def page_with_new_movement(at=3, seed=2):
    """A page whose system `at` (from 0) is indented and follows a final barline."""
    im = fx.printed(seed=seed)
    d = ImageDraw.Draw(im)
    bottom_of = lambda s: (160 + s * 220, 160 + s * 220 + 4 * fx.SPACE)  # noqa: E731
    top, bottom = bottom_of(at - 1)
    d.rectangle([fx.W - 108, top, fx.W - 101, bottom], fill=0)
    top, bottom = bottom_of(at)
    d.rectangle([0, top - 20, 210, bottom + 20], fill=255)
    for k in range(5):
        d.line([(190, top + k * fx.SPACE), (230, top + k * fx.SPACE)], fill=0, width=2)
    d.ellipse([200, top - 8, 225, bottom + 8], outline=0, width=5)
    return im


def test_segments_cover_every_system_once():
    assert movements.segments(6, []) == [(0, 6)]
    assert movements.segments(6, [3, 0, 9]) == [(0, 3), (3, 6)]
    assert movements.segments(0, [1]) == [(0, 0)]


def record(env, report, system, on):
    """A reviewer's word on whether system `system` (from 1) of page 2 begins a movement."""
    review = Review(env.pipeline())
    uid = one(report, "v.pdf")["units"][0]
    fields = dict(token=review.token, unit=uid, action="boundary")
    fields.update(file_sha=one(report, "v.pdf")["sha"], page="2", half="", system=system, on=on)
    review.decide(dict(fields, reviewer="test, not a person"), None)


def test_a_likely_start_is_suggested_and_never_cut(env):
    env.put("v.pdf", fx.pdf_bytes(fx.printed(seed=1), page_with_new_movement()))
    report = env.run()
    (only,) = items(report, "v.pdf")
    assert any("page 2 system 4 may begin a movement (score " in f for f in only["flags"])
    assert any("not split automatically" in f for f in only["flags"])
    uid = one(report, "v.pdf")["units"][0]
    assert "may begin a movement" in Review(env.pipeline()).unit(uid)


def test_a_reviewer_adds_and_moves_a_boundary(env):
    env.put("v.pdf", fx.pdf_bytes(fx.printed(seed=1), page_with_new_movement()))
    record(env, env.run(), "4", "yes")
    report = env.run()
    first, second = items(report, "v.pdf")
    assert [(s[1], s[3]) for s in first["spans"]] == [(0, ""), (1, "0-3")]
    assert [(s[1], s[3]) for s in second["spans"]] == [(1, "3-6")]
    rows = one(report, "v.pdf")["pages"]
    assert [(r["page"], r["seg"]) for r in rows] == [(1, ""), (2, "0-3"), (2, "3-6")]
    assert first["read_state"] == second["read_state"] == "ok"
    record(env, report, "4", "no")
    record(env, env.run(), "3", "yes")
    first, second = items(env.run(), "v.pdf")
    assert [s[3] for s in first["spans"]] == ["", "0-2"]
    assert [s[3] for s in second["spans"]] == ["2-6"]
    assert second["read_state"] == "ok"


def test_no_boundary_on_ordinary_pages(env):
    env.put("v.pdf", fx.pdf_bytes(fx.printed(seed=1), fx.printed(seed=2)))
    assert len(items(env.run(), "v.pdf")) == 1


def test_one_odd_pair_does_not_break_an_even_page():
    assert movements.sizes([0.9, 0.1, 0.9, 0.2, 0.45]) == [2, 2, 2]
    assert movements.sizes([0.9, 0.9, 0.02, 0.98, 0.98, 0.97, 0.01, 0.9]) == [3, 4, 2]
    assert movements.sizes([]) == [1]


def test_faint_staff_lines_are_found_for_grouping():
    page = np.full((900, 700), 240, np.uint8)
    for top in (100, 190, 330, 420):
        for line in range(5):
            page[top + 12 * line, 60:640] = 222  # too pale for the adaptive threshold
    ink = pages.binary(page)
    assert not pages.find_staves(ink)
    assert len(pages.grouping_staves(ink, page)) == 4


def test_systems_of_a_tilted_page_are_placed_on_the_page_as_scanned(env):
    straight = fx.printed(seed=1)
    tilted = straight.rotate(2, fillcolor=straight.getpixel((0, 0)))
    env.put("a.pdf", fx.pdf_bytes(straight))
    env.put("b.pdf", fx.pdf_bytes(tilted))
    env.run()
    level, turned = (_systems(env, name) for name in ("a.pdf", "b.pdf"))
    assert len(level) == len(turned) == 6
    for one_, other in zip(level, turned):
        for edge in ("top", "bottom"):
            assert abs(one_[edge] - other[edge]) < 0.003


def _systems(env, name):
    pipeline = env.pipeline()
    entry = next(e for e in pipeline.store.queue()["files"].values() if e["rel"] == name)
    page = pipeline.object_dir(entry["sha"]) / "pages" / "0001.json"
    return json.loads(page.read_text(encoding="utf-8"))["parts"][0]["systems"]
