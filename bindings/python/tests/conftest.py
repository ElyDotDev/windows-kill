from __future__ import annotations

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
    """Off Windows, where the library can't load: its status and reason sentences, read from its source."""
    if sys.platform != "win32":
        statuses, reasons = _library_texts("wk_status_string"), _library_texts("wk_reason_string")
        monkeypatch.setattr(_native, "status_text", lambda status: statuses.get(status, "unknown status"))
        monkeypatch.setattr(_native, "reason_text", lambda reason: reasons.get(reason, "unknown reason"))
