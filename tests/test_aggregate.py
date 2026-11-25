from fleetwatch.aggregate import summarize_events
from fleetwatch.models import Event

EVENTS = [
    Event("car1", 1, "E1", 1),
    Event("car1", 5, "E1", 2),
    Event("car2", 3, "E1", 1),
    Event("car2", 4, "E2", 0),
    Event("car3", 2, "E3", 2),
]


def test_group_by_source_and_code_ranked():
    rows = summarize_events(EVENTS)
    assert rows[0].key == ("car1", "E1") and rows[0].count == 2
    assert (rows[0].first_ts, rows[0].last_ts, rows[0].worst_severity) == (1, 5, 2)
    assert rows[1].key == ("car3", "E3")  # same severity, fewer events
    assert rows[-1].key == ("car2", "E2")


def test_filter_to_one_code_across_fleet():
    rows = summarize_events(EVENTS, by=("code",), codes={"E1"})
    assert len(rows) == 1 and rows[0].count == 3 and rows[0].units == 2


def test_min_severity_and_top():
    rows = summarize_events(EVENTS, min_severity=2, top=1)
    assert [r.key for r in rows] == [("car1", "E1")] and rows[0].count == 1


def test_empty():
    assert summarize_events([]) == []
