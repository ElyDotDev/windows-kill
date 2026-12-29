from __future__ import annotations

import json
import pathlib
import re
import sys
from collections.abc import Iterator

import pytest
from helpers import cleanup

from windows_kill import _native


@pytest.fixture
def pids() -> Iterator[list[int]]:
    """PIDs the test started: whatever is left of them is ended after it."""
    started: list[int] = []
    yield started
    cleanup(started)


_REPO = pathlib.Path(__file__).resolve().parents[3]


def _library_texts(function: str) -> dict[int, str]:
    """What src/core/api.cpp's wk_status_string or wk_reason_string returns, by value (include/windows_kill.h)."""
    header = (_REPO / "include" / "windows_kill.h").read_text(encoding="utf-8")
    values = {name: int(value) for name, value in re.findall(r"\b(WK_\w+) = (\d+)", header)}
    source = (_REPO / "src" / "core" / "api.cpp").read_text(encoding="utf-8")
    body = source[source.index(f"{function}(") :]
    body = body[: body.index("\n}\n")]
    texts = {}
    for constant, pieces in re.findall(r'case (WK_\w+):\s*return ((?:\s*"(?:[^"\\]|\\.)*")+);', body):
        texts[values[constant]] = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', pieces))
    return texts


@pytest.fixture(autouse=True)
def library_texts(monkeypatch: pytest.MonkeyPatch) -> None:
    """Off Windows, where the library can't load: its status and reason sentences, read from its source, and its
    names, from tests/vectors."""
    if sys.platform != "win32":
        statuses, reasons = _library_texts("wk_status_string"), _library_texts("wk_reason_string")
        monkeypatch.setattr(_native, "status_text", lambda status: statuses.get(status, "unknown status"))
        monkeypatch.setattr(_native, "reason_text", lambda reason: reasons.get(reason, "unknown reason"))
        for name, stand_in in _library_names().items():
            monkeypatch.setattr(_native, name, stand_in)


def _library_names() -> dict[str, object]:
    """Off Windows: the library's names (wk_status_name and the others), from tests/vectors, where its own tests
    check them."""
    vectors = _REPO / "tests" / "vectors"
    results = json.loads((vectors / "result-names.json").read_text(encoding="utf-8"))
    names = json.loads((vectors / "names.json").read_text(encoding="utf-8"))
    by_status = {int(k): v for k, v in results["statuses"].items()} | {8: "buffer-too-small", 9: "cancelled"}
    by_reason = {int(k): v for k, v in results["reasons"].items()}
    signals = {v: k for k, v in names["signals"].items()}
    exit_codes = {int(k): v for k, v in names["exit_codes"].items()}
    return {
        "status_names": lambda: tuple(by_status[n] for n in range(len(by_status))),
        "reason_names": lambda: (None, *(by_reason[n] for n in range(1, len(by_reason) + 1))),
        "signal_from_name": lambda text: names["spellings"].get(text, 0),
        "signal_name": signals.get,
        "method_from_name": lambda name: next((int(b) for b, n in names["methods"].items() if n == name), 0),
        "exit_code": lambda status: exit_codes.get(status, 7),
    }
