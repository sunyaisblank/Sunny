"""MusicXML: safe loading (.musicxml, .xml, .mxl), validity, joining pages and listing bars."""

from __future__ import annotations

import copy
import io
import zipfile
from collections import Counter
from fractions import Fraction

from lxml import etree

MAX_XML = 64 * 1024 * 1024


class BadScore(ValueError):
    pass


def parser():
    return etree.XMLParser(
        remove_blank_text=True,
        resolve_entities=False,
        no_network=True,
        load_dtd=False,
        huge_tree=True,
    )


def unzip_mxl(data: bytes) -> bytes:
    """The root document of a compressed score."""
    try:
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            names = z.namelist()
            root = None
            if "META-INF/container.xml" in names:
                c = etree.fromstring(_member(z, "META-INF/container.xml"), parser())
                found = c.find(".//{*}rootfile")
                root = None if found is None else found.get("full-path")
            if root not in names:
                others = sorted(
                    n
                    for n in names
                    if n.lower().endswith((".xml", ".musicxml")) and not n.startswith("META-INF")
                )
                if not others:
                    raise BadScore("compressed file holds no score")
                root = others[0]
            return _member(z, root)
    except (
        zipfile.BadZipFile,
        etree.XMLSyntaxError,
        KeyError,
        RuntimeError,
        NotImplementedError,
    ) as e:
        raise BadScore(f"damaged compressed score: {e}") from None


def _member(z: zipfile.ZipFile, name: str) -> bytes:
    with z.open(name) as f:
        data = f.read(MAX_XML + 1)
    if len(data) > MAX_XML:
        raise BadScore("score is larger than 64 MiB when unpacked")
    return data


def parse(data: bytes):
    """A checked score-partwise root."""
    if data[:4] == b"PK\x03\x04":
        data = unzip_mxl(data)
    if len(data) > MAX_XML:
        raise BadScore("score is larger than 64 MiB")
    try:
        root = etree.fromstring(data, parser())
    except etree.XMLSyntaxError as e:
        raise BadScore(f"not well-formed XML: {e.msg}") from None
    dtd = root.getroottree().docinfo.internalDTD
    if dtd is not None and list(dtd.entities()):
        raise BadScore("XML declares its own entities")
    if root.tag != "score-partwise":
        raise BadScore(f"not a partwise MusicXML score (root is {str(root.tag)[:40]})")
    parts = root.findall("part")
    listed = [s.get("id") for s in root.findall("part-list/score-part")]
    if not parts or sorted(p.get("id") or "" for p in parts) != sorted(i or "" for i in listed):
        raise BadScore("parts do not match the part list")
    if not any(p.findall("measure") for p in parts):
        raise BadScore("score has no bars")
    if root.find("part/measure/note") is None:
        raise BadScore("score has no notes or rests")
    return root


def dump(root) -> bytes:
    """Compact, so that a work fits one request line."""
    return etree.tostring(root, xml_declaration=True, encoding="UTF-8")


def bar_counts(root) -> list[int]:
    return [len(p.findall("measure")) for p in root.findall("part")]


def title_of(root) -> str:
    for path in ("work/work-title", "movement-title"):
        t = (root.findtext(path) or "").strip()
        if t:
            return t[:200]
    return ""


def join(roots):
    """Append the bars of later pages to the first, part by part (by position)."""
    base = copy.deepcopy(roots[0])
    for other in roots[1:]:
        bp, op = base.findall("part"), other.findall("part")
        before = max(len(p.findall("measure")) for p in bp)
        more = max(len(p.findall("measure")) for p in op)
        for _ in op[len(bp) :]:
            pid = f"X{len(base.findall('part')) + 1}"
            listed = etree.SubElement(base.find("part-list"), "score-part", id=pid)
            etree.SubElement(listed, "part-name").text = pid
            new = etree.SubElement(base, "part", id=pid)
            for _ in range(before):
                _empty_bar(new)
        bp = base.findall("part")
        for i, p in enumerate(bp):
            src = op[i].findall("measure") if i < len(op) else []
            for m in src:
                p.append(copy.deepcopy(m))
            for _ in range(more - len(src)):
                _empty_bar(p)
    for p in base.findall("part"):
        for i, m in enumerate(p.findall("measure"), 1):
            m.set("number", str(i))
    return base


def _empty_bar(part):
    etree.SubElement(part, "measure", number="0")


def combine_parts(roots, names):
    """One score from separately read parts that have the same number of bars."""
    base = etree.Element("score-partwise", version="4.0")
    plist = etree.SubElement(base, "part-list")
    n = 0
    for root, name in zip(roots, names):
        for p in root.findall("part"):
            n += 1
            listed = etree.SubElement(plist, "score-part", id=f"P{n}")
            etree.SubElement(listed, "part-name").text = name
            part = copy.deepcopy(p)
            part.set("id", f"P{n}")
            base.append(part)
    return base


def bars(part):
    """Per bar of a part: (notes, longest voice, time signature length, per-voice lengths, keys by staff)."""
    div, time, keys = 1, None, {}
    out = []
    for m in part.findall("measure"):
        pos = last = longest = Fraction(0)
        notes, voices = [], {}
        for ch in m:
            if ch.tag == "attributes":
                d = ch.findtext("divisions")
                if d:
                    div = int(float(d)) or 1
                t = ch.find("time")
                if t is not None and t.findtext("beats"):
                    try:
                        time = sum(
                            Fraction(int(x)) for x in t.findtext("beats").split("+")
                        ) * Fraction(4, int(t.findtext("beat-type")))
                    except (ValueError, TypeError, ZeroDivisionError):
                        time = None
                for k in ch.findall("key"):
                    try:
                        keys[k.get("number", "all")] = int(k.findtext("fifths"))
                    except (ValueError, TypeError):
                        pass
            elif ch.tag in ("backup", "forward"):
                step = Fraction(int(float(ch.findtext("duration") or 0)), div)
                pos = pos - step if ch.tag == "backup" else pos + step
                longest = max(longest, pos)
            elif ch.tag == "note":
                dur = Fraction(int(float(ch.findtext("duration") or 0)), div)
                chord = ch.find("chord") is not None
                onset = last if chord else pos
                p = ch.find("pitch")
                if p is not None:
                    name = (
                        p.findtext("step"),
                        int(float(p.findtext("alter") or 0)),
                        int(p.findtext("octave") or 4),
                    )
                    notes.append(
                        (name, onset, Fraction(0) if ch.find("grace") is not None else dur)
                    )
                if not chord:
                    last = pos
                    pos += dur
                    longest = max(longest, pos)
                    if ch.find("grace") is None:
                        v = (ch.findtext("staff") or "1", ch.findtext("voice") or "1")
                        voices[v] = pos
        out.append(dict(notes=notes, length=longest, time=time, voices=voices, keys=dict(keys)))
    return out


def bar_contents(root) -> list[Counter]:
    """Per bar, the multiset of (pitch, onset, duration) over all parts."""
    per_part = [bars(p) for p in root.findall("part")]
    out = []
    for i in range(max((len(p) for p in per_part), default=0)):
        c = Counter()
        for p in per_part:
            if i < len(p):
                c.update(p[i]["notes"])
        out.append(c)
    return out
