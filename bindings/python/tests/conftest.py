from __future__ import annotations

from collections.abc import Iterator

import pytest
from helpers import cleanup


@pytest.fixture
def pids() -> Iterator[list[int]]:
    """PIDs the test started: whatever is left of them is ended after it."""
    started: list[int] = []
    yield started
    cleanup(started)
