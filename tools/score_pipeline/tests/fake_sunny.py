"""A stand-in for sunny-mcp: the same request and response shapes, a workspace in one JSON file."""

import json
import pathlib
import sys

state = {"composers": [], "works": []}
for line in sys.stdin:
    if len(line.encode()) > 4 * 1024 * 1024:
        print(
            json.dumps(
                {"jsonrpc": "2.0", "id": None, "error": {"code": -32600, "message": "too big"}}
            ),
            flush=True,
        )
        continue
    message = json.loads(line)
    if "id" not in message:
        continue
    if message["method"] == "initialize":
        result = {
            "protocolVersion": "2025-06-18",
            "capabilities": {},
            "serverInfo": {"name": "fake"},
        }
    else:
        name, args = message["params"]["name"], message["params"]["arguments"]
        with open(
            pathlib.Path(__file__).with_name("calls.log") if False else sys.argv[1], "a"
        ) as log:
            log.write(name + "\n")
        value = {}
        if name == "workspace_open":
            state = json.loads(pathlib.Path(args["path"]).read_text())
        elif name == "workspace_save":
            pathlib.Path(args["path"]).write_text(json.dumps(state))
            value = {"success": True}
        elif name in ("list_composer_profiles", "list_corpus_works"):
            key, rows = (
                ("composers", state["composers"])
                if "composer" in name
                else ("works", state["works"])
            )
            value = {key: rows, "next_after_id": None}
        elif name == "create_composer_profile":
            args["composer_id"] = len(state["composers"]) + 1
            state["composers"].append(args)
            value = {"composer_id": args["composer_id"], "name": args["name"]}
        elif name == "ingest_batch":
            results = []
            for work in args["works"]:
                assert work["format"] in ("musicxml", "midi") and work["composer_id"] >= 1
                assert ("musicxml" in work) != ("midi_base64" in work)
                if "REFUSE" in work["title"]:
                    results.append(
                        {
                            "error": "MusicXML ingestion failed",
                            "message": "unsupported element",
                            "title": work["title"],
                        }
                    )
                    continue
                work_id = len(state["works"]) + 1
                state["works"].append(
                    {"work_id": work_id, "metadata": work, "analysis_complete": True}
                )
                results.append({"work_id": work_id, "title": work["title"], "ok": True})
            value = {"count": len(results), "results": results}
        result = {
            "content": [{"type": "text", "text": json.dumps(value)}],
            "structuredContent": value,
            "isError": False,
        }
    print(json.dumps({"jsonrpc": "2.0", "id": message["id"], "result": result}), flush=True)
