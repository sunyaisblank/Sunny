"""Read the complete records of a native realization ledger."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any


def ledger_records(data: bytes | str) -> dict[str, Any]:
    """Return the ledger with every stored reference replaced by its value.

    Schemas 1 to 3 hold complete records already. Schemas 4 and 5 store each large value once in
    ``content`` and refers to it as ``{"@": digest}``; an ordinary object whose only key consists
    of ``@`` has one more of them.
    """
    ledger = json.loads(data)
    content = {digest: value for digest, value in ledger.pop("content", [])}

    def complete(value: Any) -> Any:
        if isinstance(value, list):
            return [complete(member) for member in value]
        if not isinstance(value, dict):
            return value
        if len(value) == 1:
            ((key, member),) = value.items()
            if key == "@":
                return complete(content[member])
            if key and not key.strip("@"):
                return {key[1:]: complete(member)}
        return {key: complete(member) for key, member in value.items()}

    if ledger["schema_version"] >= 4:
        for section in ("attempts", "ordinary_attempts", "legacy_workflows"):
            ledger[section] = complete(ledger[section])
    return ledger


def read_ledger(path: Path) -> dict[str, Any]:
    """Return the complete records of one ``ledger.json``."""
    return ledger_records(path.read_bytes())
