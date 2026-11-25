import math

import pytest

from fleetwatch.limits import OK, RED, YELLOW, Limit, classify, detect_violations
from fleetwatch.models import Reading

TEMP = Limit(red_low=-10, yellow_low=0, yellow_high=35, red_high=45)


def series(values, src="u"):
    return [Reading(src, i, float(i), {"temp": v}) for i, v in enumerate(values)]


def test_classify_edges():
    assert classify(35, TEMP) == OK  # limits are inclusive
    assert classify(35.1, TEMP) == YELLOW
    assert classify(45.1, TEMP) == RED
    assert classify(-0.1, TEMP) == YELLOW
    assert classify(math.nan, TEMP) == RED


def test_bad_limit_order():
    with pytest.raises(ValueError):
        Limit(0, 10, 5, 20)


def test_single_spike_is_debounced():
    assert detect_violations(series([20, 50, 20, 20]), {"temp": TEMP}, persistence=3) == []


def test_violation_opens_closes_and_tracks_worst():
    vs = detect_violations(series([20, 40, 40, 50, 40, 20]), {"temp": TEMP}, persistence=3)
    assert len(vs) == 1
    v = vs[0]
    assert v.start_ts == 1.0 and v.end_ts == 5.0  # starts at first bad sample, ends at first good one
    assert v.level == RED and v.samples == 4


def test_open_violation_at_end_of_data():
    vs = detect_violations(series([20, 40, 40, 40]), {"temp": TEMP}, persistence=2)
    assert vs[0].end_ts is None and vs[0].level == YELLOW


def test_channels_without_limits_are_ignored():
    rs = [Reading("u", 0, 0.0, {"other": 1e9})]
    assert detect_violations(rs, {"temp": TEMP}) == []
