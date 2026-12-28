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
    assert any("movements are not split automatically" in f for f in first["flags"])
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


def changing(at, what="<time><beats>3</beats><beat-type>4</beat-type></time>", **kw):
    """A part with a change of metre (or `what`) at bar `at`."""
    xml = fx.musicxml(bars=6, **kw).decode()
    return xml.replace(
        f'<measure number="{at}">', f'<measure number="{at}"><attributes>{what}</attributes>'
    ).encode()


def duo(env, violin, cello):
    for name, data in (("violin", violin), ("cello", cello)):
        env.put(f"{name}.musicxml", data, dict(fx.RECORD, part_of="Duo", part=name))
    return env.run()


def test_parts_assemble_when_their_landmarks_agree(env):
    report = duo(env, changing(3, step="E"), changing(3, step="C"))
    (unit,) = report["units"].values()
    assert unit["kind"] == "assembly" and unit["outcome"] == "ACCEPTED" and len(unit["files"]) == 2
    assert unit["landmarks_agreed"] == 1
    assert {f["outcome"] for f in report["files"].values()} == {"ACCEPTED"}


def test_an_equal_count_alone_is_flagged(env):
    (unit,) = duo(env, fx.musicxml(step="E"), fx.musicxml())["units"].values()
    assert unit["outcome"] == "REVIEW"
    assert any("only the bar counts agree" in t for t in unit["flags"])


def test_a_landmark_at_another_bar_is_flagged(env):
    (unit,) = duo(env, changing(3, step="E"), changing(4))["units"].values()
    assert unit["outcome"] == "REVIEW"
    assert any("bar 3: violin has a metre there, cello not" in t for t in unit["flags"])


def test_a_multi_bar_rest_counts_as_its_bars():
    from lxml import etree

    from score_pipeline import check

    rest = "<measure><note><rest/><duration>4</duration></note></measure>"
    opened = (
        "<measure><attributes><measure-style><multiple-rest>3</multiple-rest></measure-style>"
        "</attributes><note><rest/><duration>4</duration></note></measure>"
    )
    last = "<measure><attributes><key><fifths>1</fifths></key></attributes></measure>"
    first = "<measure><attributes><key><fifths>0</fifths></key></attributes></measure>"
    written_out = etree.fromstring(f"<part>{first}{opened}{rest}{rest}{last}</part>")
    written_once = etree.fromstring(f"<part>{first}{opened}{last}</part>")
    assert check.alignment([written_out, written_once], ["a", "b"]) == ([], 1)


def test_parts_that_disagree_go_to_review(env):
    for name, bars in (("violin", 4), ("cello", 5)):
        env.put(
            f"{name}.musicxml", fx.musicxml(bars=bars), dict(fx.RECORD, part_of="Duo", part=name)
        )
    report = env.run()
    assert {f["outcome"] for f in report["files"].values()} == {"REVIEW"}
    assert all(any("bar counts differ" in t for t in u["flags"]) for u in report["units"].values())
