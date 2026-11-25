import pytest

from fleetwatch.models import Reading
from fleetwatch.store import RunConflictError, connect, ingest_run

READINGS = [Reading("u1", i, float(i), {"temp_c": 20.0 + i, "current_a": 1.5}) for i in range(10)]


def count(conn):
    return conn.execute("SELECT COUNT(*) FROM readings").fetchone()[0]


def test_first_load_then_rerun_is_noop():
    conn = connect()
    first = ingest_run(conn, "run1", READINGS, batch_size=3)
    assert first.inserted == 20 and first.skipped == 0
    again = ingest_run(conn, "run1", list(reversed(READINGS)))  # order doesn't matter
    assert again.already_complete and again.inserted == 0
    assert count(conn) == 20


def test_resume_after_crash():
    conn = connect()
    # simulate a crash: run row stuck in 'loading' with only part of the data written
    from fleetwatch.store import fingerprint

    with conn:
        conn.execute("INSERT INTO runs VALUES ('run1', ?, 'loading', NULL)", (fingerprint(READINGS),))
        conn.execute("INSERT INTO readings VALUES ('run1', 'u1', 'temp_c', 0.0, 20.0)")
    res = ingest_run(conn, "run1", READINGS)
    assert res.inserted == 19 and res.skipped == 1 and not res.already_complete
    assert count(conn) == 20
    assert conn.execute("SELECT status FROM runs").fetchone()[0] == "complete"


def test_same_run_id_different_data_is_refused():
    conn = connect()
    ingest_run(conn, "run1", READINGS)
    changed = READINGS[:-1] + [Reading("u1", 9, 9.0, {"temp_c": 99.0, "current_a": 1.5})]
    with pytest.raises(RunConflictError):
        ingest_run(conn, "run1", changed)
    assert count(conn) == 20


def test_two_runs_coexist():
    conn = connect()
    ingest_run(conn, "a", READINGS)
    ingest_run(conn, "b", READINGS)
    assert count(conn) == 40
