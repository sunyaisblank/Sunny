"""One queue: find files, admit them, sort their pages, read, repair, check and decide.

Every stage result is kept under a key made of the input's hash, the tool version and the settings,
and is written whole or not at all, so a rerun repeats nothing and an interrupted run resumes.
"""

from __future__ import annotations

import copy
import shutil
from pathlib import Path

from . import VERSION, admit, check, engines, mxml, pages, repair, rights
from .common import file_lock, key_of, read_json, sha256_bytes, sha256_file, write_bytes, write_json
from .config import Config
from .store import Store

SOURCES = "sources.json"
OUTCOMES = ("ACCEPTED", "REVIEW", "UNREADABLE", "REFUSED", "DUPLICATE")


class InvariantError(AssertionError):
    pass


class Pipeline:
    def __init__(self, workdir: Path, cfg: Config):
        self.store = Store(workdir)
        self.cfg = cfg
        self.say = lambda text: None

    # ================================================================ the queue
    def add(self, target: Path, sources: Path | None = None):
        """Put every file under `target` on the queue. Nothing found is left unrecorded."""
        target = Path(target).resolve()
        if not target.exists():
            raise FileNotFoundError(f"no such file or folder: {target.name}")
        base = target if target.is_dir() else target.parent
        own = self.store.root.resolve()
        manifest_path = Path(sources) if sources else base / SOURCES
        manifest = read_json(manifest_path, {}) or {}
        q = self.store.queue()
        found = [target] if target.is_file() else sorted(_walk(target), key=lambda p: p.as_posix())
        for path in found:
            if own in path.resolve().parents:
                continue
            rel = path.relative_to(base).as_posix()
            key = path.as_posix()
            if path.name == SOURCES or path.resolve() == manifest_path.resolve():
                q["not_queued"][key] = "source records, not a score"
                continue
            record = rights.merge(manifest.get("defaults"), manifest.get("files", {}).get(rel))
            password = record.pop("password", None)
            entry = dict(rel=rel, record=record, sha=None, size=None, error=None)
            try:
                if path.is_symlink() or not path.is_file():
                    entry["error"] = ["REFUSED", "a link or special file is not followed"]
                elif path.stat().st_size > self.cfg["max_file_bytes"]:
                    entry["error"] = ["REFUSED", "larger than the file size limit"]
                    entry["size"] = path.stat().st_size
                else:
                    entry["sha"], entry["size"] = sha256_file(path), path.stat().st_size
                    write_bytes(self.store.path("inputs", entry["sha"]), path.read_bytes())
            except OSError as e:
                entry["error"] = ["UNREADABLE", f"cannot be read from disk: {e.strerror}"]
            if password:
                self._passwords[entry["sha"]] = password
            q["files"][key] = entry
        unmatched = sorted(set(manifest.get("files", {})) - {e["rel"] for e in q["files"].values()})
        for rel in unmatched:
            q["not_queued"][f"{base.as_posix()}/{rel}"] = (
                "named in the source records but not found"
            )
        self.store.save_queue(q)

    @property
    def _passwords(self) -> dict:
        if not hasattr(self, "_held"):
            self._held = {}
        return self._held

    def object_dir(self, sha: str) -> Path:
        return self.store.path("objects", key_of(sha, self.cfg.key()))

    def run(self, target: Path | None = None, sources: Path | None = None) -> dict:
        with file_lock(self.store.path("run.lock")):
            if target is not None:
                self.add(target, sources)
            q = self.store.queue()
            done = set()
            for path, entry in sorted(q["files"].items()):
                if entry["error"] or entry["sha"] in done:
                    continue
                done.add(entry["sha"])
                self.say(f"file {entry['rel']}")
                try:
                    self._process(entry, Path(path).name)
                except Exception as e:  # recorded against the file; the queue goes on
                    write_json(
                        self.object_dir(entry["sha"]) / "failed.json",
                        {"reason": f"processing failed ({type(e).__name__}: {str(e)[:300]})"},
                    )
                else:
                    (self.object_dir(entry["sha"]) / "failed.json").unlink(missing_ok=True)
            return self.evaluate()

    # ================================================================ one file
    def _admit(self, entry, name) -> dict:
        folder = self.object_dir(entry["sha"])
        info = read_json(folder / "admit.json")
        if info and not (info.get("retry") and self._passwords.get(entry["sha"])):
            return info
        data = self.store.path("inputs", entry["sha"]).read_bytes()
        try:
            info = admit.admit(data, name, folder, self.cfg, self._passwords.get(entry["sha"]))
        except admit.Refusal as r:
            info = dict(refused=[r.outcome, r.reason], retry=r.retry, pages=0, kind=None, flags=[])
        write_json(folder / "admit.json", info)
        return info

    def _process(self, entry, name):
        info = self._admit(entry, name)
        if info.get("refused") or info["kind"] in ("musicxml", "midi"):
            return
        if rights.check(self._record(entry["sha"], [entry]), self.cfg)[0] == "refused":
            return  # not read: it may not be used
        folder = self.object_dir(entry["sha"])
        overrides = self._overrides(entry["sha"])
        turns = {
            d["page"]: d["degrees"]
            for d in self.store.decisions()
            if d["action"] == "turn" and d.get("sha") == entry["sha"]
        }
        for index in range(info["pages"]):
            page = self._examine(folder, info, index, turns.get(index))
            for part in page.get("parts", []):
                declared = _declared(self._record(entry["sha"], [entry]), part["class"])
                if overrides.get((index, part["half"]), declared) in pages.MUSIC:
                    self._read(folder, info, index, part)

    def _examine(self, folder, info, index, turn=None) -> dict:
        target = folder / "pages" / f"{index + 1:04d}.json"
        page = read_json(target)
        if page and page.get("turned_by_reviewer") == turn:
            return page
        # a page turned afresh is read afresh
        for half in ("", "a", "b"):
            shutil.rmtree(folder / "read" / f"{index + 1:04d}{half}", ignore_errors=True)
        try:
            source, parts = pages.examine(folder, info, index, self.cfg, turn)
        except Exception as e:  # one bad page must not lose the others
            page = dict(
                index=index,
                error=f"page cannot be opened ({type(e).__name__}: {str(e)[:200]})",
                parts=[],
            )
        else:
            for part, grey in parts:
                _save_png(folder / "pages" / f"{index + 1:04d}{part['half']}.png", grey)
            page = dict(source, parts=[p for p, _ in parts])
        page["turned_by_reviewer"] = turn
        write_json(target, page)
        return page

    # ---- stage 5
    def _attempts(self, folder, info, index, part, work: Path):
        """Inputs to try, in order: the page as it is, a larger rendering, a harder contrast."""
        name = f"{index + 1:04d}{part['half']}"
        prepared = folder / "pages" / f"{name}.png"
        if info["kind"] == "pdf" and not part["changed"]:
            single = work / "single.pdf"
            pages.single_page_pdf(folder, index, single)
            yield "the page as it is", single
        else:
            yield "the prepared page", prepared
        larger = dict(self.cfg, render_width=int(self.cfg["render_width"] * 1.5))
        forced = read_json(folder / "pages" / f"{index + 1:04d}.json").get("turned_by_reviewer")
        _, parts = pages.examine(folder, info, index, larger, forced)
        for again, grey in parts:
            if again["half"] == part["half"]:
                path = work / "larger.png"
                _save_png(path, grey)
                yield "a larger rendering", path
        import cv2

        grey = cv2.imread(str(prepared), cv2.IMREAD_GRAYSCALE)
        path = work / "contrast.png"
        _save_png(path, cv2.createCLAHE(clipLimit=2.0, tileGridSize=(8, 8)).apply(grey))
        yield "raised contrast", path

    def _read(self, folder, info, index, part):
        name = f"{index + 1:04d}{part['half']}"
        out = folder / "read" / name
        if (out / "result.json").exists():
            return
        work = out / "work"
        shutil.rmtree(work, ignore_errors=True)
        work.mkdir(parents=True)
        tried, got = [], None
        try:
            for number, (label, source) in enumerate(
                self._attempts(folder, info, index, part, work)
            ):
                if number >= self.cfg["attempts"]:
                    break
                self.say(f"  page {name}: homr reads {label}")
                got = engines.run(self.cfg, "homr", source, work / f"homr{number}")
                tried.append(dict(input=label, ok=got["ok"], reason=got["reason"]))
                if got["ok"]:
                    break
        except engines.Unavailable as e:
            write_json(out / "unavailable.json", {"reason": str(e)})
            shutil.rmtree(work, ignore_errors=True)
            return
        result = dict(
            ok=bool(got and got["ok"]), attempts=tried, second_reader=None, repair_failed=None
        )
        if result["ok"]:
            original = got["output"]
            write_bytes(out / "original.musicxml", mxml.dump(original))
            repaired = copy.deepcopy(original)
            try:
                report = repair.repair(repaired, got["log"])
                mxml.parse(mxml.dump(repaired))
            except Exception as e:  # the reading stands as the engine wrote it
                result["repair_failed"] = f"{type(e).__name__}: {str(e)[:200]}"
                repaired = original
                count = max(mxml.bar_counts(original))
                report = dict(
                    structure=[],
                    page_flags=["the repair stage failed: shown as read"],
                    bars=[
                        dict(bar=i + 1, state="doubtful", changes=[], doubts=["not checked"])
                        for i in range(count)
                    ],
                )
            write_bytes(out / "repaired.musicxml", mxml.dump(repaired))
            write_json(out / "repair.json", report)
            result["second_reader"] = self._second(folder, info, index, part, work, repaired)
        shutil.rmtree(work, ignore_errors=True)
        (out / "unavailable.json").unlink(missing_ok=True)
        write_json(out / "result.json", result)

    def _second(self, folder, info, index, part, work, reading):
        """Audiveris, on piano pages only: which bars it read the same."""
        if not self.cfg["engines"].get("audiveris"):
            return None
        parts = reading.findall("part")
        if len(parts) != 1 or parts[0].findtext(".//attributes/staves") != "2":
            return None
        source = work / "single.pdf"
        if not source.exists():
            source = folder / "pages" / f"{index + 1:04d}{part['half']}.png"
        try:
            got = engines.run(self.cfg, "audiveris", source, work / "audiveris")
        except engines.Unavailable as e:
            return dict(ok=False, reason=str(e))
        if not got["ok"]:
            return dict(ok=False, reason=got["reason"])
        write_bytes(
            folder / "read" / f"{index + 1:04d}{part['half']}" / "second.musicxml",
            mxml.dump(got["output"]),
        )
        return dict(ok=True, agrees=check.reader_agreement(reading, got["output"]))

    # ================================================================ records
    def _record(self, sha, entries) -> dict:
        """Source record of a file: the source records given with it, then anything a reviewer added."""
        base = rights.merge(*[e["record"] for e in entries])
        added = [
            d["record"]
            for d in self.store.decisions()
            if d["action"] == "rights" and d.get("sha") == sha
        ]
        return rights.merge(base, *added)

    def _overrides(self, sha) -> dict:
        return {
            (d["page"], d["half"]): d["class"]
            for d in self.store.decisions()
            if d["action"] == "page_class" and d.get("sha") == sha
        }

    # ================================================================ units, outcomes
    def evaluate(self) -> dict:
        """Group what has been read into works or movements, and give every file its one outcome."""
        q = self.store.queue()
        files, units, first = {}, {}, {}
        for path, entry in sorted(q["files"].items()):
            f = dict(
                rel=entry["rel"],
                sha=entry["sha"],
                pages=[],
                page_count=0,
                units=[],
                flags=[],
                outcome=None,
                reason="",
            )
            files[path] = f
            if entry["error"]:
                f["outcome"], f["reason"] = entry["error"]
                continue
            sha = entry["sha"]
            if sha in first:
                f["outcome"], f["reason"] = (
                    "DUPLICATE",
                    f"same content as {files[first[sha]]['rel']}",
                )
                continue
            first[sha] = path
            self._file_units(sha, entry, f, units)
        self._assemble(q, files, units, first)
        for uid, unit in units.items():
            self._finish(q, uid, unit)
        for path, f in files.items():
            if f["outcome"] is None:
                f["outcome"], f["reason"] = _file_outcome(f, units)
        _invariant(q, files, units)
        report = dict(
            version=VERSION, files=files, not_queued=q["not_queued"], totals=_totals(files, units)
        )
        write_json(self.store.path("units.json"), units)
        write_json(self.store.path("report.json"), report)
        return dict(report, units=units)

    def _file_units(self, sha, entry, f, units):
        folder = self.object_dir(sha)
        info = read_json(folder / "admit.json")
        failed = read_json(folder / "failed.json")
        if failed or info is None:
            reason = failed["reason"] if failed else "not processed yet"
            f["outcome"], f["reason"] = "REVIEW", reason + "; run again"
            return
        f["flags"] += info["flags"]
        if info.get("refused"):
            f["outcome"], f["reason"] = info["refused"]
            return
        record = self._record(sha, [entry])
        title = (
            (record.get("work") or {}).get("title") or info.get("title") or Path(entry["rel"]).stem
        )
        if info["kind"] in ("musicxml", "midi"):
            uid = key_of(sha, self.cfg.key(), "ready")
            units[uid] = dict(
                kind="ready", format=info["kind"], files=[sha], title=title, spans=[], flags=[]
            )
            f["units"] = [uid]
            return
        f["page_count"] = info["pages"]
        status, why = rights.check(record, self.cfg)
        if status == "refused":
            f["outcome"], f["reason"] = "REFUSED", why
            f["pages"] = [
                dict(page=i + 1, half="", cls="not read", disposition="refused: rights")
                for i in range(info["pages"])
            ]
            return
        overrides = self._overrides(sha)
        movements = record.get("movements") or []
        groups: list[dict] = []
        if not all((folder / "pages" / f"{i + 1:04d}.json").exists() for i in range(info["pages"])):
            f["outcome"], f["reason"] = "REVIEW", "not processed yet; run again"
            f["page_count"] = 0
            return
        for index in range(info["pages"]):
            page = read_json(folder / "pages" / f"{index + 1:04d}.json")
            if page.get("error"):
                row = dict(
                    page=index + 1, half="", cls="unreadable", disposition=None, note=page["error"]
                )
                f["pages"].append(row)
                groups.append(dict(kind="unread", cls="unreadable", movement=None, rows=[row]))
                continue
            for part in page["parts"]:
                cls = overrides.get((index, part["half"]), _declared(record, part["class"]))
                row = dict(
                    page=index + 1,
                    half=part["half"],
                    cls=cls,
                    disposition=None,
                    vector=page.get("vector"),
                    dpi=page.get("dpi"),
                    steps=part["steps"],
                    note="; ".join(
                        part["reasons"]
                        + part["flags"]
                        + ([page["warning"]] if page.get("warning") else [])
                    ),
                )
                if (index, part["half"]) in overrides:
                    row["note"] = (
                        f"class set by a reviewer (measured {part['class']}); " + row["note"]
                    )
                f["pages"].append(row)
                if cls in ("text", "blank"):
                    row["disposition"] = f"set aside: {cls}"
                    if cls == "text" and groups:
                        groups[-1]["closed"] = True
                    continue
                kind = "scan" if cls in pages.MUSIC else "unread"
                movement = next(
                    (
                        n
                        for n, m in enumerate(movements)
                        if m["pages"][0] <= index + 1 <= m["pages"][1]
                    ),
                    None,
                )
                last = groups[-1] if groups else None
                if (
                    last
                    and not last.get("closed")
                    and last["kind"] == kind
                    and last["movement"] == movement
                    and (kind == "scan" or last["cls"] == cls)
                ):
                    last["rows"].append(row)
                else:
                    groups.append(dict(kind=kind, cls=cls, movement=movement, rows=[row]))
        if not groups:
            blank = all(r["cls"] == "blank" for r in f["pages"])
            groups = [
                dict(kind="nomusic", cls="blank" if blank else "text", movement=None, rows=[])
            ]
        for n, g in enumerate(groups):
            spans = [[sha, r["page"] - 1, r["half"]] for r in g["rows"]]
            uid = key_of(sha, self.cfg.key(), g["kind"], spans)
            named = movements[g["movement"]]["title"] if g["movement"] is not None else ""
            unit = dict(
                kind=g["kind"],
                format="musicxml",
                files=[sha],
                spans=spans,
                flags=[],
                title=title
                + (f" - {named}" if named else f" ({n + 1})" if len(groups) > 1 else ""),
                movement=named or None,
                cls=g["cls"],
            )
            for r in g["rows"]:
                if g["kind"] == "scan" and r["cls"] == "uncertain_music":
                    unit["flags"].append(
                        f"page {r['page']}{r['half']}: {r['note']}. No reading is claimed for "
                        "handwriting: treat this one as unverified"
                    )
            if g["kind"] == "scan" and len(g["rows"]) > 1 and g["movement"] is None:
                unit["flags"].append(
                    "movement boundaries were not determined: check where movements begin"
                )
            units[uid] = unit
            f["units"].append(uid)
            for r in g["rows"]:
                r["disposition"] = uid

    def _reading(self, uid, unit) -> tuple[object | None, list[dict], list[str], str]:
        """The unit's score as read: (root, bars, flags, state). State: ok, unreadable, pending, partial."""
        roots, bars, flags, failed, pending = [], [], [], [], []
        for sha, index, half in unit["spans"]:
            folder = self.object_dir(sha)
            name = f"{index + 1:04d}{half}"
            read = folder / "read" / name
            result = read_json(read / "result.json")
            label = f"page {index + 1}{half}"
            if result is None:
                why = read_json(read / "unavailable.json", {}).get("reason", "not read yet")
                pending.append(f"{label}: {why}")
                continue
            if not result["ok"]:
                why = result["attempts"][-1]["reason"] if result["attempts"] else "no attempt"
                failed.append(
                    f"{label}: nothing read after {len(result['attempts'])} attempts ({why})"
                )
                continue
            root = mxml.parse((read / "repaired.musicxml").read_bytes())
            report = read_json(read / "repair.json")
            part = next(
                p
                for p in read_json(folder / "pages" / f"{index + 1:04d}.json")["parts"]
                if p["half"] == half
            )
            second = result.get("second_reader") or {}
            agrees = second.get("agrees") or []
            regions = _regions(root, part)
            flags += [f"{label}: {t}" for t in report["structure"] + report["page_flags"]]
            if second and not second["ok"]:
                flags.append(f"{label}: the second reader gave nothing ({second['reason']})")
            for i, b in enumerate(report["bars"]):
                bars.append(
                    dict(
                        state=b["state"],
                        notes=b["changes"] + b["doubts"],
                        page=index + 1,
                        half=half,
                        file=sha,
                        region=regions[i] if i < len(regions) else None,
                        second=agrees[i] if i < len(agrees) else None,
                    )
                )
            roots.append(root)
        if roots and len({len(r.findall("part")) for r in roots}) > 1:
            flags.append("pages have different numbers of parts: check that the parts line up")
        flags = pending + failed + flags
        if not roots:
            return None, [], flags, "pending" if pending else "unreadable"
        return mxml.join(roots), bars, flags, "partial" if failed or pending else "ok"

    def _assemble(self, q, files, units, first):
        """Join separately read parts of one work where their bar counts agree."""
        groups: dict[str, list] = {}
        for sha, path in first.items():
            record = self._record(sha, [q["files"][path]])
            if record.get("part_of") and files[path]["units"]:
                groups.setdefault(record["part_of"], []).append(
                    (record.get("order", 0), record.get("part") or Path(path).stem, sha, path)
                )
        for name, members in sorted(groups.items()):
            members.sort()
            uids = [files[m[3]]["units"] for m in members]
            problem = None
            roots = []
            if len(members) < 2:
                problem = "only one part of this set was found"
            elif any(len(u) != 1 or units[u[0]]["kind"] not in ("scan", "ready") for u in uids):
                problem = "a part is not a single readable movement"
            elif any(units[u[0]].get("format") == "midi" for u in uids):
                problem = "MIDI parts are not assembled"
            else:
                for u in uids:
                    root = self.current(u[0], units[u[0]])[0]
                    if root is None:
                        problem = "a part has no reading"
                        break
                    roots.append(root)
            if roots and not problem:
                counts = [max(mxml.bar_counts(r)) for r in roots]
                if len(set(counts)) > 1:
                    problem = "bar counts differ: " + ", ".join(
                        f"{m[1]} {c}" for m, c in zip(members, counts)
                    )
            if problem:
                for u in uids:
                    for uid in u:
                        units[uid]["flags"].append(f"parts of '{name}' not assembled: {problem}")
                        units[uid]["needs_review"] = True
                continue
            old = [u[0] for u in uids]
            uid = key_of("parts", old)
            unit = dict(
                kind="assembly",
                format="musicxml",
                title=name,
                members=old,
                files=[m[2] for m in members],
                names=[m[1] for m in members],
                spans=[s for u in old for s in units[u]["spans"]],
                flags=[f"{m[1]}: {t}" for m, u in zip(members, old) for t in units[u]["flags"]],
                parts={u: units[u] for u in old},
                scanned=any(units[u]["kind"] == "scan" for u in old),
            )
            for u, m in zip(old, members):
                del units[u]
                files[m[3]]["units"] = [uid]
                for row in files[m[3]]["pages"]:
                    if row["disposition"] == u:
                        row["disposition"] = uid
            units[uid] = unit

    def _as_read(self, uid, unit):
        """(root, bars, flags, state) before anyone's decision."""
        if unit["kind"] == "scan":
            return self._reading(uid, unit)
        if unit["kind"] == "assembly":
            got = [self.current(u, unit["parts"][u]) for u in unit["members"]]
            if any(g[0] is None for g in got):
                return None, [], [], "unreadable"
            bars = max((g[1] for g in got), key=len)
            flags = [f for g in got for f in g[2]]
            state = "ok" if all(g[3] == "ok" for g in got) else "partial"
            return mxml.combine_parts([g[0] for g in got], unit["names"]), bars, flags, state
        if unit["kind"] == "ready":
            folder = self.object_dir(unit["files"][0])
            if unit["format"] == "midi":
                return None, [], [], "ok"
            return mxml.parse((folder / "score.musicxml").read_bytes()), [], [], "ok"
        return None, [], [], "unread"

    def current(self, uid, unit):
        """(root, bars, flags, state, sha of the score that would be ingested, replaced by a person)."""
        root, bars, flags, state = self._as_read(uid, unit)
        replaced = [
            d for d in self.store.decisions() if d["action"] == "replace" and d.get("unit") == uid
        ]
        if replaced:
            data = self.store.replacement(uid, replaced[-1]["sha"])
            root, state = mxml.parse(data), "ok"
            if max(mxml.bar_counts(root)) != len(bars):
                bars = []
        if root is not None:
            data = mxml.dump(root)
        elif unit.get("format") == "midi":
            data = (self.object_dir(unit["files"][0]) / "score.mid").read_bytes()
        else:
            data = None
        return root, bars, flags, state, sha256_bytes(data) if data else None, bool(replaced), data

    def _finish(self, q, uid, unit):
        root, bars, flags, state, sha, replaced, data = self.current(uid, unit)
        unit["read_state"], unit["sha"], unit["replaced"] = state, sha, replaced
        unit["flags"] = flags + [f for f in unit["flags"] if f not in flags]
        if root is not None:
            found = check.check(root)
            unit["flags"] += found["flags"]
            if not bars:
                bars = [
                    dict(
                        state="consistent",
                        notes=[],
                        page=None,
                        half="",
                        file=None,
                        region=None,
                        second=None,
                    )
                    for _ in range(max(mxml.bar_counts(root)))
                ]
            for i, b in enumerate(bars):
                extra = found["bars"].get(i + 1, [])
                b.update(bar=i + 1, checks=extra)
                if extra and unit["kind"] != "ready":
                    b["state"] = "doubtful"
        unit["bars"] = bars
        unit["counts"] = {
            s: sum(b["state"] == s for b in bars) for s in ("doubtful", "repaired", "consistent")
        }
        records, rights_state = {}, []
        for file_sha in unit["files"]:
            entries = [e for e in q["files"].values() if e["sha"] == file_sha]
            records[file_sha] = self._record(file_sha, entries[:1])
            rights_state.append(rights.check(records[file_sha], self.cfg))
        unit["record"] = records[unit["files"][0]]
        unit["rights"] = next(
            (r for r in rights_state if r[0] == "refused"),
            next((r for r in rights_state if r[0] == "unknown"), ("ok", "")),
        )
        if data:
            write_bytes(
                self.store.path("readings", uid + (".mid" if root is None else ".musicxml")), data
            )
        unit["outcome"], unit["reason"] = decide(unit, self.store.decisions(), uid)


def _declared(record, measured) -> str:
    """Where the source record says the music is handwritten or old notation, that is believed."""
    said = {"handwritten": "handwritten", "other": "other_notation"}.get(record.get("notation"))
    return said if said and measured in pages.MUSIC else measured


def is_scan(unit) -> bool:
    return unit["kind"] != "ready" and not (unit["kind"] == "assembly" and not unit["scanned"])


def accepted_by(unit, decisions, uid) -> dict | None:
    """The review record that accepts exactly the score as it now stands, if there is one."""
    mine = [
        d
        for d in decisions
        if d.get("unit") == uid and d["action"] in ("accept", "reject", "replace")
    ]
    last = mine[-1] if mine else None
    if (
        last
        and last["action"] == "accept"
        and last.get("reviewer")
        and unit["sha"]
        and last.get("sha") == unit["sha"]
    ):
        return last
    return None


def decide(unit, decisions, uid) -> tuple[str, str]:
    """The only place an outcome is given. A scan is ACCEPTED only on a matching review record."""
    status, why = unit["rights"]
    if status == "refused":
        return "REFUSED", why
    mine = [
        d
        for d in decisions
        if d.get("unit") == uid and d["action"] in ("accept", "reject", "replace")
    ]
    if mine and mine[-1]["action"] == "reject":
        return (
            "REFUSED",
            f"rejected by {mine[-1]['reviewer']}: {mine[-1].get('note') or 'no reason given'}",
        )
    approval = accepted_by(unit, decisions, uid)
    state = unit["read_state"]
    if unit["kind"] == "nomusic":
        if unit["cls"] == "blank":
            return "UNREADABLE", "every page is blank"
        return (
            "REVIEW",
            "no printed music was found on any page: confirm, or correct the page classes",
        )
    if state == "unread" and not approval:
        what = {
            "handwritten": "handwritten music",
            "other_notation": "older or other notation",
            "unreadable": "a page that cannot be opened",
        }.get(unit.get("cls"), "not read")
        return "REVIEW", f"{what}: no reading is claimed"
    if state == "unreadable":
        return "UNREADABLE", next(
            (f for f in unit["flags"] if "nothing read" in f), "nothing could be read"
        )
    if state == "pending":
        return "REVIEW", "not read: " + next(iter(unit["flags"]), "run again")
    needs_person = is_scan(unit) or unit.get("needs_review") or unit["replaced"]
    if needs_person and not approval:
        return "REVIEW", "a person must check this reading" if is_scan(
            unit
        ) else "a person must check this score"
    if status == "unknown":
        return "REVIEW", why
    return (
        "ACCEPTED",
        f"accepted by {approval['reviewer']}" if approval else "ready-made score, checks passed",
    )


def _file_outcome(f, units) -> tuple[str, str]:
    mine = [units[u] for u in f["units"]]
    for outcome in ("REVIEW", "ACCEPTED", "UNREADABLE", "REFUSED"):
        hit = [u for u in mine if u["outcome"] == outcome]
        if hit:
            more = f" ({len(hit)} of {len(mine)} items)" if len(mine) > 1 else ""
            return outcome, hit[0]["reason"] + more
    raise InvariantError(f"{f['rel']} has no outcome")


def _invariant(q, files, units):
    """Pages in = pages accounted for; every file exactly one outcome."""
    if set(files) != set(q["files"]):
        raise InvariantError("the queue and the report name different files")
    for f in files.values():
        if f["outcome"] not in OUTCOMES:
            raise InvariantError(f"{f['rel']}: no single outcome")
        seen = [(r["page"], r["half"]) for r in f["pages"]]
        if len(seen) != len(set(seen)) or {p for p, _ in seen} != set(
            range(1, f["page_count"] + 1)
        ):
            raise InvariantError(
                f"{f['rel']}: {f['page_count']} pages in, {len({p for p, _ in seen})} accounted for"
            )
        for r in f["pages"]:
            d = r["disposition"]
            if d is None or (d not in units and not d.startswith(("set aside", "refused"))):
                raise InvariantError(f"{f['rel']}: page {r['page']} has no disposition")


def _totals(files, units) -> dict:
    def count(rows):
        return {o: sum(r["outcome"] == o for r in rows) for o in OUTCOMES}

    return dict(
        files=len(files),
        file_outcomes=count(files.values()),
        items=len(units),
        item_outcomes=count(units.values()),
        pages=sum(f["page_count"] for f in files.values()),
    )


def _regions(root, part) -> list:
    """For each bar of a page, the box [x0, y0, x1, y1] of its system on the original page (0..1)."""
    first = root.find("part")
    system, of_bar = 0, []
    for i, m in enumerate(first.findall("measure")):
        p = m.find("print")
        if i and p is not None and p.get("new-system") == "yes":
            system += 1
        of_bar.append(system)
    staves, (w, h) = part["systems_hint"], part["size"]
    count = system + 1
    out = []
    for s in of_bar:
        y0, y1 = 0.0, 1.0
        if staves and len(staves) % count == 0:
            n = len(staves) // count
            y0, y1 = staves[s * n][0] - 0.02, staves[(s + 1) * n - 1][1] + 0.02
        ax, ay = pages.back(part["to_original"], 0, max(0.0, y0) * h)
        bx, by = pages.back(part["to_original"], w, min(1.0, y1) * h)
        out.append(
            [
                round(min(ax, bx), 4),
                round(min(ay, by), 4),
                round(max(ax, bx), 4),
                round(max(ay, by), 4),
            ]
        )
    return out


def _walk(folder: Path):
    for p in folder.iterdir():
        if p.is_dir() and not p.is_symlink():
            yield from _walk(p)
        else:
            yield p


def _save_png(path: Path, grey):
    import cv2

    ok, data = cv2.imencode(".png", grey)
    if not ok:
        raise RuntimeError("page image cannot be written")
    write_bytes(path, data.tobytes())
