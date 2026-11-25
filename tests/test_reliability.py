import math

import pytest

from fleetwatch.reliability import (
    find_silences,
    find_stale_sources,
    fleet_mtbf,
    merge_intervals,
    reliability_stats,
)


def test_stale_sources_sorted_and_never_seen():
    out = find_stale_sources({"a": 90, "b": 50, "c": 99}, now=100, timeout=5, expected=["a", "b", "c", "d"])
    assert out == [("d", math.inf), ("b", 50), ("a", 10)]


def test_find_silences_mid_and_open():
    ts = [0, 1, 2, 10, 11]
    assert find_silences(ts, timeout=5) == [(2, 10)]
    assert find_silences(ts, timeout=5, window_end=30) == [(2, 10), (11, None)]


def test_merge_intervals():
    assert merge_intervals([(5, 7), (0, 2), (1, 3), (7, 8)]) == [(0, 3), (5, 8)]


def test_reliability_basic():
    st = reliability_stats([(10, 20), (50, 60)], 0, 100)
    assert st.failures == 2 and st.downtime == 20 and st.uptime == 80
    assert st.mtbf == 40 and st.mttr == 10 and st.availability == pytest.approx(0.8)
    assert st.availability == pytest.approx(st.mtbf / (st.mtbf + st.mttr))


def test_reliability_clips_merges_and_closes_open():
    st = reliability_stats([(-5, 5), (3, 8), (95, None)], 0, 100)
    assert st.failures == 2 and st.downtime == 8 + 5


def test_reliability_no_failures():
    st = reliability_stats([], 0, 100)
    assert st.mtbf == math.inf and st.mttr == 0 and st.availability == 1


def test_fleet_mtbf_is_pooled_not_averaged():
    a = reliability_stats([(0, 10)], 0, 100)  # 90 up, 1 failure
    b = reliability_stats([], 0, 100)  # 100 up, 0 failures -> inf MTBF alone
    assert fleet_mtbf([a, b]) == 190
    assert fleet_mtbf([b]) == math.inf


def test_bad_window():
    with pytest.raises(ValueError):
        reliability_stats([], 10, 10)
