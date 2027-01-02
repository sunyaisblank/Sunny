"""Settings. Everything that changes a result is part of the cache key."""

from __future__ import annotations

import copy
import tempfile
from pathlib import Path

from . import VERSION
from .common import key_of, read_json

DEFAULTS = {
    "engines": {
        # {input} is a private copy of one page, {outdir} an empty folder.
        "homr": {"command": ["homr", "{input}"], "version": "", "env": {}, "timeout": 900},
        # Second reader for piano only. null to leave it out.
        "audiveris": None,
    },
    "attempts": 3,
    # A read lost to a passing fault (such as graphics memory) is tried again, after retry_wait s.
    "transient_retries": 3,
    "retry_wait": 60,
    "render_width": 2000,
    "deskew_min_degrees": 2.5,
    "max_file_bytes": 500 * 1024 * 1024,
    "max_pages": 2000,
    "max_page_pixels": 80_000_000,
    "rights_allowed": [
        "public_domain",
        "cc0",
        "cc_by",
        "cc_by_sa",
        "cc_by_nc",
        "cc_by_nc_sa",
        "own_work",
        "permission",
    ],
    "composer_cutoff_year": 1955,
    "gpu_lock": None,
    # A trained page model (its JSON card); null to judge pages by rule.
    "page_model": None,
    "sunny": {"command": None, "workspace": None, "env": {}},
}

# Settings that do not change what a page reads as.
NOT_IN_KEY = (
    "sunny",
    "gpu_lock",
    "rights_allowed",
    "composer_cutoff_year",
    "transient_retries",
    "retry_wait",
)


class Config(dict):
    @classmethod
    def load(cls, path: Path | None = None) -> Config:
        cfg = cls(copy.deepcopy(DEFAULTS))
        if path:
            given = read_json(path)
            if not isinstance(given, dict):
                raise ValueError(f"no settings in {path}")
            unknown = set(given) - set(DEFAULTS)
            if unknown:
                raise ValueError(f"unknown settings: {', '.join(sorted(unknown))}")
            for k, v in given.items():
                if k in ("engines", "sunny"):
                    cfg[k].update(v)
                else:
                    cfg[k] = v
        return cfg

    def key(self) -> str:
        settings = {k: v for k, v in self.items() if k not in NOT_IN_KEY}
        card = settings.pop("page_model")
        if card:  # the card names the model's hash, so a changed model reads again
            settings["page_model"] = Path(card).read_text(encoding="utf-8")
        return key_of(VERSION, settings)

    def gpu_lock(self) -> Path:
        return Path(self["gpu_lock"] or Path(tempfile.gettempdir()) / "sunny-score-gpu.lock")
