"""The durable state of one work folder. Outcomes are never stored as facts: they are computed from
the stage results and the append-only records of what people decided."""

from __future__ import annotations

import datetime
from pathlib import Path

from .common import append_line, read_json, read_lines, sha256_bytes, write_bytes, write_json

ACTIONS = ("accept", "reject", "replace", "page_class", "turn", "rights", "boundary", "in_step")


class Store:
    def __init__(self, root: Path):
        self.root = Path(root).resolve()  # engines run in their own folders
        self.root.mkdir(parents=True, exist_ok=True)

    def path(self, *parts) -> Path:
        return self.root.joinpath(*parts)

    # ---- the queue
    def queue(self) -> dict:
        return read_json(self.path("queue.json"), {"files": {}, "not_queued": {}})

    def save_queue(self, q):
        write_json(self.path("queue.json"), q)

    # ---- records made by people
    def _index(self):
        """The log read once, and again only when it has changed: (all, by file, by item)."""
        try:
            s = self.path("decisions.jsonl").stat()
            seen = (s.st_size, s.st_mtime_ns)
        except FileNotFoundError:
            seen = None
        held = getattr(self, "_held", None)
        if held is None or held[0] != seen:
            entries = read_lines(self.path("decisions.jsonl"))
            by_file, by_unit = {}, {}
            for d in entries:
                if d.get("sha") and d.get("action") in ("rights", "page_class", "turn", "boundary"):
                    by_file.setdefault(d["sha"], []).append(d)
                if d.get("unit"):
                    by_unit.setdefault(d["unit"], []).append(d)
            held = self._held = (seen, entries, by_file, by_unit)
        return held

    def decisions(self) -> list[dict]:
        return self._index()[1]

    def about_file(self, sha: str) -> list[dict]:
        return self._index()[2].get(sha, [])

    def about_unit(self, uid: str) -> list[dict]:
        return self._index()[3].get(uid, [])

    def record(self, action: str, reviewer: str, **fields) -> dict:
        if action not in ACTIONS:
            raise ValueError(f"unknown action {action}")
        if not isinstance(reviewer, str) or not reviewer.strip():
            raise ValueError("a decision needs the name of the person making it")
        now = datetime.datetime.now(datetime.UTC).isoformat(timespec="seconds")
        entry = dict(action=action, reviewer=reviewer.strip()[:100], at=now, **fields)
        append_line(self.path("decisions.jsonl"), entry)
        return entry

    def keep_replacement(self, uid: str, data: bytes) -> str:
        sha = sha256_bytes(data)
        write_bytes(self.path("replacements", uid, sha + ".musicxml"), data)
        return sha

    def replacement(self, uid: str, sha: str) -> bytes:
        return self.path("replacements", uid, sha + ".musicxml").read_bytes()

    def units(self) -> dict:
        return read_json(self.path("units.json"), {})
