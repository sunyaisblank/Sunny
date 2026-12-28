"""Stage 8: accepted items as the exact batches Sunny's MCP ingestion takes.

Contract used (sunny-mcp, JSON-RPC over stdio, one message per line, request line at most 4 MiB):
workspace_open, list_composer_profiles, create_composer_profile, list_corpus_works,
ingest_batch {works: [{title, composer_id, format, musicxml | midi_base64, ...}]}, workspace_save.
Sunny computes its own ingestion confidence; the source record and review state travel in
source_description and tags. The tag sp:<hash> makes a repeated ingest add nothing.
"""

from __future__ import annotations

import base64
import json
import os
import queue
import subprocess
import threading
from pathlib import Path

from . import VERSION, rights
from .common import append_line, sha256_bytes, write_json

LINE_LIMIT = 4 * 1024 * 1024
BATCH_BYTES = LINE_LIMIT - 64 * 1024
BATCH_WORKS = 50
OPTIONAL = (
    "opus",
    "year_composed",
    "instrumentation",
    "genre",
    "movement",
    "is_reduction",
    "original_instrumentation",
    "quantise_grid",
)


def works(pipeline, report) -> tuple[list[dict], list[dict]]:
    """(entries to ingest, entries that cannot be sent). Only ACCEPTED items whose bytes still match."""
    out, unsendable = [], []
    for uid, unit in sorted(report["units"].items()):
        if unit["outcome"] != "ACCEPTED":
            continue
        is_midi = unit.get("format") == "midi" and not unit["replaced"]
        path = pipeline.store.path("readings", uid + (".mid" if is_midi else ".musicxml"))
        data = path.read_bytes()
        if (
            sha256_bytes(data) != unit["sha"]
            or rights.check(unit["record"], pipeline.cfg)[0] != "ok"
        ):
            unsendable.append(
                dict(unit=uid, title=unit["title"], reason="changed since it was accepted")
            )
            continue
        record, work = unit["record"], unit["record"].get("work") or {}
        if not is_scanned(unit):
            confidence = (
                "ready-made score, checks passed"
                if not unit["replaced"]
                else f"score supplied in review, {unit['reason']}"
            )
        else:
            c = unit["counts"]
            confidence = (
                f"machine reading{' replaced in review' if unit['replaced'] else ''}, {unit['reason']}; "
                f"bars {c['doubtful']} doubtful, {c['repaired']} repaired, {c['consistent']} unflagged"
            )
        entry = {"title": unit["title"][:200], "format": "midi" if is_midi else "musicxml"}
        if is_midi:
            entry["midi_base64"] = base64.b64encode(data).decode("ascii")
        else:
            entry["musicxml"] = data.decode("utf-8", errors="strict")
        entry["source_description"] = rights.source_description(
            record, unit["files"][0], confidence
        )
        for name in OPTIONAL:
            if name in work:
                entry[name] = work[name]
        if unit.get("movement"):
            entry.setdefault("movement", unit["movement"])
        entry["tags"] = sorted(
            set(work.get("tags", []))
            | {
                tag_of(unit),
                "score-pipeline " + VERSION,
                "read-from-scan-reviewed" if is_scanned(unit) else "ready-made",
            }
        )
        item = dict(unit=uid, composer=record["composer"], entry=entry)
        if len(json.dumps(entry)) + 1024 > BATCH_BYTES:
            unsendable.append(
                dict(
                    unit=uid,
                    title=unit["title"],
                    reason="too large for one request line (4 MiB): split the work",
                )
            )
        else:
            out.append(item)
    return out, unsendable


def is_scanned(unit) -> bool:
    return unit["kind"] == "scan" or bool(unit.get("scanned"))


def tag_of(unit) -> str:
    return "sp:" + unit["sha"][:24]


def batches(items):
    batch, size = [], 0
    for item in items:
        n = len(json.dumps(item["entry"])) + 64
        if batch and (size + n > BATCH_BYTES or len(batch) >= BATCH_WORKS):
            yield batch
            batch, size = [], 0
        batch.append(item)
        size += n
    if batch:
        yield batch


class ServerError(RuntimeError):
    pass


class Sunny:
    """A sunny-mcp process."""

    def __init__(self, command, env=None, timeout=600):
        self.timeout, self.next = timeout, 0
        self.process = subprocess.Popen(
            command,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            env={**os.environ, **(env or {})},
        )
        self.lines: queue.Queue = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        self._request(
            "initialize",
            {
                "protocolVersion": "2025-06-18",
                "capabilities": {},
                "clientInfo": {"name": "sunny-score-pipeline", "version": VERSION},
            },
        )
        self._send({"jsonrpc": "2.0", "method": "notifications/initialized"})

    def _pump(self):
        for line in self.process.stdout:
            self.lines.put(line)
        self.lines.put(None)

    def _send(self, message):
        line = json.dumps(message, separators=(",", ":")).encode() + b"\n"
        if len(line) > LINE_LIMIT:
            raise ServerError("request is over the line limit")
        self.process.stdin.write(line)
        self.process.stdin.flush()

    def _request(self, method, params):
        self.next += 1
        self._send({"jsonrpc": "2.0", "id": self.next, "method": method, "params": params})
        while True:
            try:
                line = self.lines.get(timeout=self.timeout)
            except queue.Empty:
                raise ServerError(f"no answer to {method} in {self.timeout} s") from None
            if line is None:
                raise ServerError("sunny-mcp closed the connection")
            message = json.loads(line)
            if message.get("id") != self.next:
                continue
            if "error" in message:
                raise ServerError(f"{method}: {message['error'].get('message')}")
            return message["result"]

    def call(self, tool, **arguments) -> dict:
        result = self._request("tools/call", {"name": tool, "arguments": arguments})
        value = result.get("structuredContent")
        if value is None:
            value = json.loads(result["content"][0]["text"])
        if result.get("isError") or (isinstance(value, dict) and "error" in value):
            raise ServerError(f"{tool}: {value.get('message') or value.get('error')}")
        return value

    def pages(self, tool, key):
        after = 0
        while after is not None:
            page = self.call(tool, after_id=after, limit=200)
            yield from page[key]
            after = page["next_after_id"]

    def close(self):
        try:
            self.process.stdin.close()
            self.process.wait(30)
        except (OSError, subprocess.TimeoutExpired):
            self.process.kill()


def dry_run(pipeline, report) -> dict:
    items, unsendable = works(pipeline, report)
    folder = pipeline.store.path("batches")
    for old in folder.glob("batch-*.json"):
        old.unlink()
    count = 0
    for count, batch in enumerate(batches(items), 1):
        rows = [dict(b["entry"], composer_id=f"<id of {b['composer']['name']}>") for b in batch]
        write_json(folder / f"batch-{count:03d}.json", {"works": rows})
    return dict(sent=0, prepared=len(items), batches=count, unsendable=unsendable)


def ingest(pipeline, report, connect=Sunny) -> dict:
    settings = pipeline.cfg["sunny"]
    if not settings.get("command") or not settings.get("workspace"):
        raise ServerError(
            "set sunny.command and sunny.workspace: without a saved workspace nothing is kept"
        )
    workspace = str(Path(settings["workspace"]).resolve())
    items, unsendable = works(pipeline, report)
    totals = dict(
        accepted=len(items) + len(unsendable),
        added=0,
        already_present=0,
        refused_by_sunny=[],
        unsendable=unsendable,
        batches=0,
    )
    server = connect(settings["command"], settings.get("env"))
    try:
        if Path(workspace).exists():
            server.call("workspace_open", path=workspace)
        present = {
            t
            for w in server.pages("list_corpus_works", "works")
            for t in w.get("metadata", {}).get("tags", [])
            if t.startswith("sp:")
        }
        todo = [i for i in items if not present & set(i["entry"]["tags"])]
        totals["already_present"] = len(items) - len(todo)
        composers = {
            (c["name"], c.get("death_year")): c["composer_id"]
            for c in server.pages("list_composer_profiles", "composers")
        }
        for item in todo:
            c = item["composer"]
            key = (c["name"], c.get("died"))
            if key not in composers:
                years = {
                    k: c[n] for k, n in (("birth_year", "born"), ("death_year", "died")) if n in c
                }
                composers[key] = server.call("create_composer_profile", name=c["name"], **years)[
                    "composer_id"
                ]
            item["entry"]["composer_id"] = composers[key]
        for batch in batches(todo):
            receipt = server.call("ingest_batch", works=[b["entry"] for b in batch])
            results = receipt["results"]
            if len(results) != len(batch):
                raise ServerError(f"{len(batch)} works sent, {len(results)} receipts returned")
            server.call("workspace_save", path=workspace)
            totals["batches"] += 1
            for item, result in zip(batch, results):
                ok = bool(result.get("ok"))
                append_line(
                    pipeline.store.path("ingest.jsonl"),
                    dict(
                        unit=item["unit"],
                        ok=ok,
                        work_id=result.get("work_id"),
                        error=None if ok else result.get("message") or result.get("error"),
                    ),
                )
                if ok:
                    totals["added"] += 1
                else:
                    totals["refused_by_sunny"].append(
                        dict(
                            unit=item["unit"],
                            title=item["entry"]["title"],
                            reason=result.get("message") or result.get("error"),
                        )
                    )
    finally:
        server.close()
    return totals
