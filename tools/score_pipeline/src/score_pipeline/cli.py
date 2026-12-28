"""sunny-scores: run the queue, look at it, record decisions and ingest."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

from . import ingest, review
from .common import Busy
from .config import Config
from .pipeline import Pipeline


def table(report) -> str:
    lines = ["file\tpages\tclasses\toutcome\treason"]
    for f in sorted(report["files"].values(), key=lambda f: f["rel"]):
        classes = ",".join(f"{r['page']}{r['half']}:{r['cls']}" for r in f["pages"]) or "-"
        lines.append(f"{f['rel']}\t{f['page_count']}\t{classes}\t{f['outcome']}\t{f['reason']}")
    lines += [
        f"{k.rsplit('/', 1)[-1]}\t-\t-\tnot queued\t{v}"
        for k, v in sorted(report["not_queued"].items())
    ]
    lines.append("totals: " + json.dumps(report["totals"], sort_keys=True))
    return "\n".join(lines).encode("utf-8", "replace").decode()


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(prog="sunny-scores", description=__doc__)
    ap.add_argument(
        "--work",
        type=Path,
        default=Path("score-work"),
        help="folder that holds the queue and results",
    )
    ap.add_argument("--config", type=Path, help="settings file (JSON)")
    sub = ap.add_subparsers(dest="command", required=True)
    run = sub.add_parser("run", help="queue a file or folder and process the queue")
    run.add_argument("target", type=Path, nargs="?")
    run.add_argument(
        "--sources",
        type=Path,
        help="source and rights records (default: sources.json beside the files)",
    )
    sub.add_parser("status", help="print every file and its outcome")
    web = sub.add_parser("review", help="serve the review page on this machine only")
    web.add_argument("--port", type=int, default=8765)
    put = sub.add_parser("ingest", help="send accepted items to sunny-mcp")
    put.add_argument("--dry-run", action="store_true", help="only write the batches")
    a = ap.parse_args(argv)
    try:
        pipeline = Pipeline(a.work, Config.load(a.config))
        if a.command == "run":
            pipeline.say = lambda text: print(text, file=sys.stderr, flush=True)
            print(table(pipeline.run(a.target, a.sources)))
        elif a.command == "status":
            print(table(pipeline.evaluate()))
        elif a.command == "review":
            http = review.server(pipeline, a.port)
            print(f"review page: http://127.0.0.1:{http.server_address[1]}/  (Ctrl+C to stop)")
            try:
                http.serve_forever()
            except KeyboardInterrupt:
                pass
            pipeline.evaluate()  # the report files are written when the reviewing is over
        else:
            report = pipeline.evaluate()
            act = ingest.dry_run if a.dry_run else ingest.ingest
            print(json.dumps(act(pipeline, report), indent=1))
    except (Busy, FileNotFoundError, ValueError, ingest.ServerError) as e:
        print(f"sunny-scores: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
