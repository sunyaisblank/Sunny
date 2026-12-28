import fixtures as fx
from conftest import items, one


def test_pages_join_in_order_and_text_separates_movements(env):
    env.put(
        "v.pdf",
        fx.pdf_bytes(
            fx.printed(seed=1), fx.printed(seed=2), fx.text(), fx.printed(seed=3), fx.blank()
        ),
    )
    report = env.run()
    first, second = items(report, "v.pdf")
    assert [s[1] for s in first["spans"]] == [0, 1] and [s[1] for s in second["spans"]] == [3]
    assert len(first["bars"]) == 8 and [b["page"] for b in first["bars"]] == [1] * 4 + [2] * 4
    assert any("movement boundaries" in f for f in first["flags"])
    assert first["bars"][0]["region"] is not None
    pages = one(report, "v.pdf")["pages"]
    assert [p["disposition"].split(":")[0] == "set aside" for p in pages] == [
        False,
        False,
        True,
        False,
        True,
    ]


def test_named_movements_from_the_source_record(env):
    record = dict(
        fx.RECORD,
        movements=[{"title": "Allegro", "pages": [1, 1]}, {"title": "Largo", "pages": [2, 2]}],
    )
    env.put("v.pdf", fx.pdf_bytes(fx.printed(seed=1), fx.printed(seed=2)), record)
    assert [u["movement"] for u in items(env.run(), "v.pdf")] == ["Allegro", "Largo"]


def test_parts_assemble_when_bar_counts_agree(env):
    for name, step in (("violin", "E"), ("cello", "C")):
        env.put(
            f"{name}.musicxml", fx.musicxml(step=step), dict(fx.RECORD, part_of="Duo", part=name)
        )
    report = env.run()
    (unit,) = report["units"].values()
    assert unit["kind"] == "assembly" and unit["outcome"] == "ACCEPTED" and len(unit["files"]) == 2
    assert {f["outcome"] for f in report["files"].values()} == {"ACCEPTED"}


def test_parts_that_disagree_go_to_review(env):
    for name, bars in (("violin", 4), ("cello", 5)):
        env.put(
            f"{name}.musicxml", fx.musicxml(bars=bars), dict(fx.RECORD, part_of="Duo", part=name)
        )
    report = env.run()
    assert {f["outcome"] for f in report["files"].values()} == {"REVIEW"}
    assert all(any("bar counts differ" in t for t in u["flags"]) for u in report["units"].values())
