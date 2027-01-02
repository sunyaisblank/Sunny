import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).parent))

import fixtures  # noqa: E402
from score_pipeline.config import Config  # noqa: E402
from score_pipeline.pipeline import Pipeline  # noqa: E402


class Env:
    def __init__(self, tmp: Path):
        self.tmp = tmp
        self.inbox = tmp / "inbox"
        self.inbox.mkdir()
        self.engine = fixtures.Engine(tmp / "engine")
        self.cfg = Config.load()
        self.cfg["engines"] = {"homr": self.engine.spec(), "audiveris": None}
        self.cfg["gpu_lock"] = str(tmp / "gpu.lock")
        self.records = {}

    def put(self, name: str, data: bytes, record=fixtures.RECORD):
        path = self.inbox / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        if record is not None:
            self.records[name] = record
            (self.inbox / "sources.json").write_text(json.dumps({"files": self.records}))
        return path

    def pipeline(self) -> Pipeline:
        return Pipeline(self.tmp / "work", self.cfg)

    def run(self):
        return self.pipeline().run(self.inbox)


def one(report, name):
    return next(f for f in report["files"].values() if f["rel"] == name)


def items(report, name):
    return [report["units"][u] for u in one(report, name)["units"]]


@pytest.fixture
def env(tmp_path):
    return Env(tmp_path)
