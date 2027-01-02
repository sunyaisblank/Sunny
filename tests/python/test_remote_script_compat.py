"""The Remote Script must stay loadable by the oldest Python that Live embeds."""

from __future__ import annotations

import ast
from pathlib import Path

import pytest

# Live 11 embeds Python 3.7; Live 12 embeds 3.11. The script is loaded by
# Live's own interpreter, not by the project's development interpreter.
_OLDEST_LIVE_PYTHON = (3, 7)
_REPOSITORY = Path(__file__).parents[2]
_LIVE_SOURCES = [
    *sorted((_REPOSITORY / "remote_script" / "Sunny").glob("*.py")),
    *sorted((_REPOSITORY / "tools/live_qualification/SunnyHostProbe").glob("*.py")),
]
_each_live_source = pytest.mark.parametrize(
    "source", _LIVE_SOURCES, ids=lambda path: f"{path.parent.name}/{path.name}"
)


@_each_live_source
def test_remote_script_parses_under_the_oldest_live_python(source: Path) -> None:
    """Syntax newer than Live 11's interpreter would fail at control-surface load."""
    ast.parse(source.read_text(encoding="utf-8"), feature_version=_OLDEST_LIVE_PYTHON)


@_each_live_source
def test_remote_script_calls_zip_without_the_python_310_strict_keyword(source: Path) -> None:
    """zip(strict=...) parses under 3.7 but raises TypeError there when it runs."""
    tree = ast.parse(source.read_text(encoding="utf-8"))
    offending = [
        node.lineno
        for node in ast.walk(tree)
        if isinstance(node, ast.Call)
        and isinstance(node.func, ast.Name)
        and node.func.id == "zip"
        and any(keyword.arg == "strict" for keyword in node.keywords)
    ]
    assert offending == []


@_each_live_source
def test_remote_script_does_not_expect_a_socket_timeout_to_be_a_timeout_error(source: Path) -> None:
    """Before Python 3.10 socket.timeout was a separate OSError, so this clause misses it."""
    tree = ast.parse(source.read_text(encoding="utf-8"))
    handlers = [node for node in ast.walk(tree) if isinstance(node, ast.ExceptHandler)]
    offending = [
        handler.lineno
        for handler in handlers
        if handler.type is not None
        and any(getattr(name, "id", None) == "TimeoutError" for name in ast.walk(handler.type))
    ]
    assert offending == []
