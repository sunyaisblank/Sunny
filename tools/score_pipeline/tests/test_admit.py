import io

import fixtures as fx
from conftest import one


def test_every_admission_state_has_a_recorded_outcome(env):
    scan = fx.pdf_bytes(fx.printed())
    env.put("empty.pdf", b"")
    env.put("notes.docx", b"just some words")
    env.put("garbage.pdf", b"not a pdf at all")
    env.put("header-only.pdf", b"%PDF-1.7\nnothing else")
    env.put("damaged.pdf", fx.damaged(scan))
    env.put("owner.pdf", fx.encrypted(fx.pdf_bytes(fx.printed(seed=3)), user=""))
    env.put("user.pdf", fx.encrypted(fx.pdf_bytes(fx.printed(seed=4)), user="open"))
    env.put(
        "known.pdf",
        fx.encrypted(fx.pdf_bytes(fx.printed(seed=5)), user="open"),
        dict(fx.RECORD, password="open"),
    )
    env.put("wrong.jpg", fx.pdf_bytes(fx.printed(seed=6)))
    env.put("first.pdf", fx.pdf_bytes(fx.printed(seed=7)))
    env.put("copy/second.pdf", fx.pdf_bytes(fx.printed(seed=7)))
    tiff = io.BytesIO()
    fx.printed(seed=8).save(tiff, "TIFF", save_all=True, append_images=[fx.blank(), fx.text()])
    env.put("pages.tiff", tiff.getvalue())
    env.put("broken.png", b"\x89PNG\r\n\x1a\n" + b"0" * 40)
    env.put("bad.mid", b"MThd\x00\x00")
    env.put("silent.mid", fx.midi(notes=False))
    env.put("bad.musicxml", b"<score-partwise><part></score-partwise>")
    env.put(
        "bomb.xml",
        b'<?xml version="1.0"?><!DOCTYPE s [<!ENTITY a "aaaa">]><score-partwise>&a;</score-partwise>',
    )
    env.put("bad.mxl", b"PK\x03\x04 broken")
    report = env.run()
    got = {f["rel"]: f["outcome"] for f in report["files"].values()}
    assert got == {
        "empty.pdf": "UNREADABLE",
        "notes.docx": "REFUSED",
        "garbage.pdf": "UNREADABLE",
        "header-only.pdf": "UNREADABLE",
        "damaged.pdf": "REVIEW",
        "owner.pdf": "REVIEW",
        "user.pdf": "REFUSED",
        "known.pdf": "REVIEW",
        "wrong.jpg": "REVIEW",
        "first.pdf": "DUPLICATE",
        "copy/second.pdf": "REVIEW",
        "pages.tiff": "REVIEW",
        "broken.png": "UNREADABLE",
        "bad.mid": "UNREADABLE",
        "silent.mid": "UNREADABLE",
        "bad.musicxml": "UNREADABLE",
        "bomb.xml": "UNREADABLE",
        "bad.mxl": "UNREADABLE",
    }
    assert "password" in one(report, "user.pdf")["reason"]
    assert any("repaired" in f for f in one(report, "damaged.pdf")["flags"])
    assert any("extension" in f for f in one(report, "wrong.jpg")["flags"])
    assert [r["cls"] for r in one(report, "pages.tiff")["pages"]] == [
        "printed_music",
        "blank",
        "text",
    ]
    assert report["totals"]["files"] == 18
    stored = (env.tmp / "work").rglob("*.json")
    assert not any('"open"' in p.read_text(encoding="utf-8") for p in stored), (
        "a password was stored"
    )


def test_password_given_later_is_used(env):
    env.put("user.pdf", fx.encrypted(fx.pdf_bytes(fx.printed()), user="open"))
    assert one(env.run(), "user.pdf")["outcome"] == "REFUSED"
    env.put("user.pdf", (env.inbox / "user.pdf").read_bytes(), dict(fx.RECORD, password="open"))
    assert one(env.run(), "user.pdf")["outcome"] == "REVIEW"


def test_ready_made_scores_skip_reading(env):
    env.put("a.musicxml", fx.musicxml())
    env.put("b.mxl", fx.mxl(fx.musicxml(step="D")))
    env.put("c.mid", fx.midi())
    report = env.run()
    assert {f["outcome"] for f in report["files"].values()} == {"ACCEPTED"}
    assert env.engine.calls() == []
