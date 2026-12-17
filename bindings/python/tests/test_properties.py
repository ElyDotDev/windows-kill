"""Property tests: the option rules, for any input, as the README and the C header state them."""

from __future__ import annotations

import math

import pytest
from hypothesis import given
from hypothesis import strategies as st

from windows_kill import _api

MAX_WAIT = _api._MAX_WAIT_MS
seconds = st.one_of(
    st.floats(allow_nan=True, allow_infinity=True),
    st.integers(min_value=-(2**40), max_value=2**40),
    st.floats(min_value=0, max_value=MAX_WAIT / 1000),
)


@given(seconds)
def test_a_time_becomes_whole_milliseconds_or_is_refused(value: float) -> None:
    try:
        ms = _api._check_ms("wait", value, MAX_WAIT)
    except ValueError:
        assert math.isnan(value) or value < 0 or value * 1000 > MAX_WAIT
        return
    assert 0 <= ms <= MAX_WAIT
    if value == math.inf:
        assert ms == MAX_WAIT
    else:
        assert ms >= value * 1000 - 1e-6  # rounded up, never down
        assert ms <= value * 1000 + 1
        assert (ms == 0) == (value == 0)  # a positive time never becomes 0


@given(st.one_of(st.booleans(), st.text(), st.none(), st.lists(st.integers())))
def test_a_time_that_is_not_a_number_is_a_type_error(value: object) -> None:
    with pytest.raises(TypeError):
        _api._check_ms("wait", value, MAX_WAIT)


waits = st.one_of(st.none(), st.floats(min_value=0, max_value=4_000_000), st.just(math.inf))


@given(wait=waits, force_after=waits, sig=st.sampled_from(["SIGINT", "SIGTERM", "SIGBREAK", "SIGKILL", 0, 2, 9]))
def test_wait_and_force_after_follow_their_rules(wait: float | None, force_after: float | None, sig: object) -> None:
    def call() -> _api._Request:
        return _api._prepare(4, sig, wait=wait, force_after=force_after, methods=None, trace=False, tree=False)

    if force_after is not None:
        force_ms = _api._check_ms("force_after", force_after, MAX_WAIT)
        wait_ms = None if wait is None else _api._check_ms("wait", wait, MAX_WAIT)
        if sig in ("SIGKILL", 9, 0):
            with pytest.raises(ValueError, match="force_after does not apply"):
                call()
            return
        if wait_ms is not None and wait_ms < force_ms:
            with pytest.raises(ValueError, match="must not be less than force_after"):
                call()
            return
        request = call()
        assert request.force_after_ms == force_ms
        assert request.wait_ms == (min(force_ms + 5000, MAX_WAIT) if wait is None else wait_ms)
        assert request.wait_ms >= request.force_after_ms
        return
    try:
        request = call()
    except ValueError:
        # signal 0 takes no wait
        assert sig == 0
        assert wait is not None
        assert _api._IS_WINDOWS
        return
    assert request.force_after_ms == -1
    assert request.wait_ms == (-1 if wait is None else _api._check_ms("wait", wait, MAX_WAIT))


@given(st.lists(st.one_of(st.sampled_from(list(_api._METHOD_BITS)), st.text(max_size=8), st.integers()), max_size=6))
def test_methods_are_known_names_or_refused(methods: list[object]) -> None:
    def call() -> _api._Request:
        return _api._prepare(4, "SIGINT", wait=None, methods=methods, trace=False, tree=False)

    if not methods or any(m not in _api._METHOD_BITS for m in methods):
        with pytest.raises(ValueError, match="methods"):
            call()
        return
    bits = 0
    for m in methods:
        bits |= _api._METHOD_BITS[str(m)]
    assert call().methods == bits
