"""Small generated inputs. No third-party scores."""

import io
import sys
import zipfile
from pathlib import Path

import mido
import numpy as np
import pikepdf
from PIL import Image, ImageDraw

W, H, SPACE = 1200, 1600, 12


def printed(staves=6, lines=5, barlines=True, seed=0) -> Image.Image:
    """An engraved-looking page: staves, a dense sign at the left of each, notes and barlines."""
    rng = np.random.default_rng(seed)
    im = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(im)
    for s in range(staves):
        top = 160 + s * 220
        bottom = top + (lines - 1) * SPACE
        for k in range(lines):
            d.line([(100, top + k * SPACE), (W - 100, top + k * SPACE)], fill=0, width=2)
        # the clef and key: left end of every staff
        d.ellipse([110, top - 8, 135, bottom + 8], outline=0, width=5)
        d.rectangle([140, top + 4, 146, bottom - 4], fill=0)
        d.rectangle([152, top + 8, 156, bottom - 8], fill=0)
        for n in range(16):
            x = 190 + n * 55 + int(rng.integers(0, 8))
            y = top + int(rng.integers(0, lines * 2 - 1)) * SPACE // 2
            d.ellipse([x, y - 5, x + 15, y + 5], fill=0)
            d.line([(x + 14, y), (x + 14, y - 3 * SPACE)], fill=0, width=2)
        if barlines:
            for x in (100, 405, 625, 845, W - 101):
                d.line([(x, top), (x, bottom)], fill=0, width=2)
    return im


def text() -> Image.Image:
    im = Image.new("L", (W, H), 255)
    d = ImageDraw.Draw(im)
    for i in range(40):
        d.text(
            (120, 120 + i * 32),
            "Preface to the edition, with remarks on the sources " * 2,
            fill=0,
            font_size=18,
        )
    return im


def blank() -> Image.Image:
    return Image.new("L", (W, H), 255)


def spread() -> Image.Image:
    im = Image.new("L", (2 * W, H), 255)
    im.paste(printed(seed=1), (0, 0))
    im.paste(printed(seed=2), (W, 0))
    return im


def pdf_bytes(*images) -> bytes:
    out = io.BytesIO()
    images[0].save(out, "PDF", save_all=True, append_images=list(images[1:]), resolution=150)
    with pikepdf.open(io.BytesIO(out.getvalue())) as pdf:
        again = io.BytesIO()
        pdf.save(again, deterministic_id=True)
    return again.getvalue()


def encrypted(data: bytes, user: str, owner: str = "owner-secret") -> bytes:
    out = io.BytesIO()
    with pikepdf.open(io.BytesIO(data)) as pdf:
        pdf.save(out, encryption=pikepdf.Encryption(user=user, owner=owner))
    return out.getvalue()


def damaged(data: bytes) -> bytes:
    """The cross-reference table and trailer are lost."""
    return data[: data.rindex(b"xref")]


def musicxml(bars=4, title="Little piece", step="C", fifths=0, beats=4, duration=4) -> bytes:
    measures = []
    for i in range(1, bars + 1):
        attributes = (
            (
                f"<attributes><divisions>1</divisions><key><fifths>{fifths}</fifths></key>"
                f"<time><beats>{beats}</beats><beat-type>4</beat-type></time>"
                "<clef><sign>G</sign><line>2</line></clef></attributes>"
            )
            if i == 1
            else ""
        )
        note = (
            f"<note><pitch><step>{step}</step><octave>4</octave></pitch><duration>{duration}</duration>"
            "<voice>1</voice><type>whole</type></note>"
        )
        measures.append(f'<measure number="{i}">{attributes}{note}</measure>')
    return (
        f'<?xml version="1.0" encoding="UTF-8"?><score-partwise version="4.0"><work><work-title>{title}'
        '</work-title></work><part-list><score-part id="P1"><part-name>Piano</part-name></score-part>'
        f'</part-list><part id="P1">{"".join(measures)}</part></score-partwise>'
    ).encode()


def mxl(xml: bytes) -> bytes:
    out = io.BytesIO()
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr(
            "META-INF/container.xml",
            '<container><rootfiles><rootfile full-path="score.xml"/></rootfiles></container>',
        )
        z.writestr("score.xml", xml)
    return out.getvalue()


def midi(notes=True) -> bytes:
    mid = mido.MidiFile()
    track = mido.MidiTrack()
    mid.tracks.append(track)
    if notes:
        track.append(mido.Message("note_on", note=60, velocity=64, time=0))
        track.append(mido.Message("note_off", note=60, velocity=0, time=480))
    out = io.BytesIO()
    mid.save(file=out)
    return out.getvalue()


RECORD = {
    "composer": {"name": "Test Composer", "died": 1900, "basis": "fixture"},
    "edition": {"description": "Generated for tests", "rights": "cc0", "basis": "fixture"},
}

FAKE_ENGINE = """
import os, pathlib, sys, time
mode = os.environ.get("FAKE_MODE", "good")
source = pathlib.Path(sys.argv[1])
with open(os.environ["FAKE_LOG"], "a") as f:
    f.write(str(source) + "\\n")
print("Found 6 staffs")
if mode == "hang":
    time.sleep(60)
if mode in ("no_memory", "no_memory_twice"):
    seen = pathlib.Path(__file__).with_name("failures")
    count = len(seen.read_text()) if seen.exists() else 0
    if mode == "no_memory" or count < 2:
        seen.write_text("x" * (count + 1))
        print("RuntimeError: CUDA_ERROR_OUT_OF_MEMORY: failed to allocate")
        sys.exit(1)
if mode == "nothing":
    sys.exit(0)
if mode == "junk":
    source.with_suffix(".musicxml").write_text("<not a score")
    sys.exit(0)
source.with_suffix(".musicxml").write_bytes(pathlib.Path(os.environ["FAKE_SCORE"]).read_bytes())
source.write_bytes(b"the engine may spoil its own copy")
if mode == "write_then_hang":
    time.sleep(60)
sys.exit(3 if mode == "bad_exit" else 0)
"""


class Engine:
    """A stand-in for a reading program: a real process that writes a real file."""

    def __init__(self, folder: Path, score: bytes | None = None):
        folder.mkdir(parents=True, exist_ok=True)
        self.script, self.log, self.score = (
            folder / "engine.py",
            folder / "calls.txt",
            folder / "score.musicxml",
        )
        self.script.write_text(FAKE_ENGINE)
        self.score.write_bytes(score or musicxml())

    def spec(self, mode="good", timeout=60):
        return {
            "command": [sys.executable, str(self.script), "{input}"],
            "timeout": timeout,
            "env": {"FAKE_MODE": mode, "FAKE_LOG": str(self.log), "FAKE_SCORE": str(self.score)},
        }

    def calls(self) -> list[str]:
        return self.log.read_text().splitlines() if self.log.exists() else []
