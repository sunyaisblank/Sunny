"""Stage 1: what a file is, and whether its pages can be opened."""

from __future__ import annotations

import io
from pathlib import Path

import mido
import pikepdf
from PIL import Image

from . import mxml
from .common import write_bytes

EXTENSIONS = {
    "pdf": {".pdf"},
    "png": {".png"},
    "jpeg": {".jpg", ".jpeg"},
    "tiff": {".tif", ".tiff"},
    "bmp": {".bmp"},
    "musicxml": {".musicxml", ".xml"},
    "mxl": {".mxl"},
    "midi": {".mid", ".midi"},
}
IMAGES = ("png", "jpeg", "tiff", "bmp")


class Refusal(Exception):
    """A recorded end for a file: outcome UNREADABLE or REFUSED, with the reason."""

    def __init__(self, outcome: str, reason: str, retry: bool = False):
        super().__init__(reason)
        self.outcome, self.reason, self.retry = outcome, reason, retry


def sniff(data: bytes) -> str | None:
    head = data[:1024]
    if b"%PDF-" in head:
        return "pdf"
    if head.startswith(b"\x89PNG\r\n\x1a\n"):
        return "png"
    if head.startswith(b"\xff\xd8\xff"):
        return "jpeg"
    if head[:4] in (b"II*\x00", b"MM\x00*"):
        return "tiff"
    if head.startswith(b"BM"):
        return "bmp"
    if head.startswith(b"MThd"):
        return "midi"
    if head.startswith(b"PK\x03\x04"):
        return "mxl"
    stripped = head.lstrip(b"\xef\xbb\xbf\xff\xfe\x00 \t\r\n")
    if stripped.startswith(b"<"):
        return "musicxml"
    return None


def admit(data: bytes, name: str, folder: Path, cfg, password: str | None = None) -> dict:
    """Checks a file and leaves a private, openable copy in `folder`. Raises Refusal."""
    if not data:
        raise Refusal("UNREADABLE", "the file is empty")
    kind = sniff(data)
    suffix = Path(name).suffix.lower()
    if kind is None:
        if suffix == ".pdf":
            raise Refusal(
                "UNREADABLE",
                "named .pdf but holds no PDF header: damaged beyond repair or not a PDF",
            )
        raise Refusal("REFUSED", "unsupported file format")
    flags = []
    if suffix not in EXTENSIONS[kind]:
        flags.append(f"extension '{suffix[:12]}' does not match the content ({kind})")
    info = dict(kind=kind, flags=flags, pages=0)
    if kind == "pdf":
        info.update(_pdf(data, folder / "doc.pdf", cfg, password, flags))
    elif kind in IMAGES:
        info["pages"] = _image(data, cfg)
        write_bytes(folder / "doc.img", data)
    elif kind == "midi":
        _midi(data)
        write_bytes(folder / "score.mid", data)
    else:
        try:
            root = mxml.parse(data)
        except mxml.BadScore as e:
            raise Refusal("UNREADABLE", str(e)) from None
        info["kind"] = "musicxml"
        info["title"] = mxml.title_of(root)
        write_bytes(folder / "score.musicxml", mxml.dump(root))
    return info


def _pdf(data, target, cfg, password, flags) -> dict:
    encrypted = False
    try:
        try:
            pdf = pikepdf.open(io.BytesIO(data))
        except pikepdf.PasswordError:
            if not password:
                raise Refusal(
                    "REFUSED", "encrypted: a password is needed and none was supplied", retry=True
                ) from None
            try:
                pdf = pikepdf.open(io.BytesIO(data), password=password)
            except pikepdf.PasswordError:
                raise Refusal(
                    "REFUSED", "encrypted: the supplied password is wrong", retry=True
                ) from None
        with pdf:
            encrypted = pdf.is_encrypted
            count = len(pdf.pages)
            if count == 0:
                raise Refusal("UNREADABLE", "the PDF has no pages")
            if count > cfg["max_pages"]:
                raise Refusal(
                    "REFUSED",
                    f"{count} pages is over the limit of {cfg['max_pages']}: split the file",
                )
            out = io.BytesIO()
            pdf.save(out, deterministic_id=True, encryption=False)
            warnings = list(pdf.get_warnings()) if hasattr(pdf, "get_warnings") else []
    except pikepdf.PdfError as e:
        raise Refusal(
            "UNREADABLE", f"damaged PDF that cannot be repaired: {str(e).splitlines()[0][-160:]}"
        ) from None
    if encrypted:
        flags.append(
            "encrypted; opened "
            + ("with the supplied password" if password else "without a password")
        )
    if warnings:
        flags.append(
            f"damaged PDF, repaired on opening ({len(warnings)} warnings): check no page is missing"
        )
    write_bytes(target, out.getvalue())
    return dict(pages=count, repaired=bool(warnings))


def _image(data, cfg) -> int:
    Image.MAX_IMAGE_PIXELS = cfg["max_page_pixels"]
    try:
        with Image.open(io.BytesIO(data)) as im:
            count = getattr(im, "n_frames", 1)
            if count > cfg["max_pages"]:
                raise Refusal(
                    "REFUSED",
                    f"{count} pages is over the limit of {cfg['max_pages']}: split the file",
                )
            for i in range(count):
                im.seek(i)
                if im.width * im.height > cfg["max_page_pixels"]:
                    raise Refusal("REFUSED", "page image is larger than the pixel limit")
                im.load()
    except Refusal:
        raise
    except Image.DecompressionBombError:
        raise Refusal("REFUSED", "page image is larger than the pixel limit") from None
    except Exception as e:  # Pillow raises many types on damaged data
        raise Refusal("UNREADABLE", f"damaged image: {type(e).__name__}") from None
    return count


def _midi(data):
    try:
        mid = mido.MidiFile(file=io.BytesIO(data), clip=False)
    except Exception as e:  # mido raises several types on damaged data
        raise Refusal("UNREADABLE", f"damaged MIDI file: {type(e).__name__}") from None
    if not any(m.type == "note_on" and m.velocity > 0 for t in mid.tracks for m in t):
        raise Refusal("UNREADABLE", "MIDI file holds no notes")
