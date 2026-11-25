from fleetwatch.pipeline import format_report, run_pipeline
from fleetwatch.sim import simulate_fleet
from fleetwatch.store import connect


def test_end_to_end_finds_injected_faults():
    stream = simulate_fleet(units=5, duration_s=600, seed=1, silent_units=1, hot_units=1)
    conn = connect()
    rep = run_pipeline(stream, conn, "t1")

    assert rep.trailing_bytes == 0
    assert rep.silences["unit-100"], "silent unit should be detected"
    assert rep.reliability["unit-100"].availability < 1
    assert any(v.source == "unit-101" and v.channel == "temp_c" for v in rep.violations)
    assert rep.ingest.inserted > 0
    assert "fleet MTBF" in format_report(rep)

    again = run_pipeline(stream, conn, "t1")
    assert again.ingest.already_complete


def test_clean_fleet_has_no_faults():
    stream = simulate_fleet(units=3, duration_s=120, seed=2, loss=0, duplicate=0, late=0,
                            silent_units=0, hot_units=0)
    rep = run_pipeline(stream, connect(), "clean")
    assert rep.gaps == [] and rep.violations == [] and rep.duplicates == 0
    assert all(not iv for iv in rep.silences.values())
