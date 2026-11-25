from fleetwatch.can_bus import FaultConfinement, NodeState, Transition


def test_starts_error_active():
    fc = FaultConfinement()
    assert fc.state is NodeState.ERROR_ACTIVE and (fc.tec, fc.rec) == (0, 0)
    assert fc.transitions == []


def test_sixteen_tx_errors_is_passive_boundary():
    fc = FaultConfinement()
    for _ in range(15):
        fc.tx_error()
    assert fc.tec == 120 and fc.state is NodeState.ERROR_ACTIVE
    fc.tx_error()  # 16th: TEC = 128
    assert fc.tec == 128 and fc.state is NodeState.ERROR_PASSIVE
    assert fc.transitions == [Transition(15, NodeState.ERROR_ACTIVE, NodeState.ERROR_PASSIVE)]


def test_thirty_two_tx_errors_is_bus_off_boundary():
    fc = FaultConfinement()
    for _ in range(31):
        fc.tx_error()
    assert fc.tec == 248 and fc.state is NodeState.ERROR_PASSIVE  # 255 would still not be bus-off
    fc.tx_error()  # 32nd: TEC = 256 > 255
    assert fc.state is NodeState.BUS_OFF
    assert [t.new for t in fc.transitions] == [NodeState.ERROR_PASSIVE, NodeState.BUS_OFF]
    assert fc.transitions[-1].step == 31


def test_rec_alone_goes_passive_but_never_bus_off():
    fc = FaultConfinement()
    for _ in range(127):
        fc.rx_error()
    assert fc.state is NodeState.ERROR_ACTIVE
    fc.rx_error()
    assert fc.rec == 128 and fc.state is NodeState.ERROR_PASSIVE
    for _ in range(5000):
        fc.rx_error()
    assert fc.state is NodeState.ERROR_PASSIVE and fc.tec == 0


def test_successes_floor_at_zero():
    fc = FaultConfinement()
    fc.tx_success()
    fc.rx_success()
    assert (fc.tec, fc.rec) == (0, 0) and fc.transitions == []


def test_successful_frames_walk_back_to_active():
    fc = FaultConfinement()
    for _ in range(16):
        fc.tx_error()
    assert fc.state is NodeState.ERROR_PASSIVE
    fc.tx_success()  # TEC 127
    assert fc.state is NodeState.ERROR_ACTIVE
    assert [t.new for t in fc.transitions] == [NodeState.ERROR_PASSIVE, NodeState.ERROR_ACTIVE]


def test_rx_success_clamps_rec_above_127():
    fc = FaultConfinement()
    for _ in range(200):
        fc.rx_error()
    fc.rx_success()
    assert fc.rec == 127 and fc.state is NodeState.ERROR_ACTIVE


def test_bus_off_is_sticky_and_ignores_events():
    fc = FaultConfinement()
    for _ in range(32):
        fc.tx_error()
    tec = fc.tec
    for _ in range(1000):
        fc.tx_success()
        fc.rx_success()
    assert fc.state is NodeState.BUS_OFF and fc.tec == tec


def test_recovery_needs_128_recessive_sequences():
    fc = FaultConfinement()
    for _ in range(32):
        fc.tx_error()
    fc.observe_recessive_sequences(127)
    assert fc.recover() is False and fc.state is NodeState.BUS_OFF
    fc.observe_recessive_sequences(1)
    assert fc.recover() is True
    assert fc.state is NodeState.ERROR_ACTIVE and (fc.tec, fc.rec) == (0, 0)
    assert fc.transitions[-1].new is NodeState.ERROR_ACTIVE
    # counter was consumed: a second bus-off needs a fresh 128
    for _ in range(32):
        fc.tx_error()
    assert fc.recover() is False


def test_recover_when_not_bus_off_is_noop():
    fc = FaultConfinement()
    fc.observe_recessive_sequences(500)  # ignored outside bus-off
    assert fc.recover() is False and fc.transitions == []


# --- BusMonitor -----------------------------------------------------------------

import statistics

import pytest

from fleetwatch.can_bus import BusMonitor


def test_monitor_stats_match_statistics_module():
    mon = BusMonitor({0x100: 0.01})
    ts = [0.0, 0.010, 0.021, 0.029, 0.040, 0.052]
    for t in ts:
        mon.on_frame(0x100, t)
    gaps = [b - a for a, b in zip(ts, ts[1:])]
    s = mon.stats(0x100)
    assert s.count == 6
    assert s.mean_period == pytest.approx(statistics.mean(gaps))
    assert s.jitter == pytest.approx(statistics.pstdev(gaps))
    assert s.min_gap == pytest.approx(min(gaps)) and s.max_gap == pytest.approx(max(gaps))


def test_monitor_stats_with_zero_or_one_frame():
    mon = BusMonitor({1: 1.0})
    assert mon.stats(1).count == 0 and mon.stats(1).mean_period is None
    mon.on_frame(1, 5.0)
    s = mon.stats(1)
    assert s.count == 1 and s.mean_period is None and s.jitter is None
    assert mon.stats(99) is None


def test_monitor_steady_bus_has_zero_jitter():
    mon = BusMonitor({1: 0.5})
    for i in range(10):
        mon.on_frame(1, i * 0.5)
    assert mon.stats(1).jitter == pytest.approx(0.0, abs=1e-12)


def test_monitor_timeout_boundary_is_strict():
    mon = BusMonitor({1: 1.0}, timeout_factor=3.0)
    mon.on_frame(1, 10.0)
    assert mon.check(13.0) == []  # exactly 3 periods is not yet late
    assert mon.check(13.5) == [(1, 3.5)]


def test_monitor_never_seen_id_counts_from_start():
    mon = BusMonitor({1: 1.0, 2: 1.0}, start=100.0)
    mon.on_frame(1, 101.0)
    assert mon.check(102.5) == []
    assert mon.check(103.5) == [(2, 3.5)]  # 2 never appeared; silent since start
    assert mon.stats(2).count == 0


def test_monitor_per_id_periods_and_ordering():
    mon = BusMonitor({1: 0.01, 2: 1.0})
    mon.on_frame(1, 0.0)
    mon.on_frame(2, 0.0)
    # at t=0.5 the fast message is long dead, the slow one is fine
    assert [i for i, _ in mon.check(0.5)] == [1]
    assert mon.check(10.0) == [(1, 10.0), (2, 10.0)]  # equal silence: ties by ID


def test_monitor_unknown_ids_counted_separately():
    mon = BusMonitor({1: 1.0})
    mon.on_frame(0x7FF, 1.0)
    mon.on_frame(0x7FF, 2.0)
    mon.on_frame(0x123, 2.0)
    assert mon.unknown_ids == {0x7FF: 2, 0x123: 1}
    assert mon.stats(1).count == 0
    assert mon.check(0.5) == []


def test_monitor_out_of_order_frames_ignored_and_counted():
    mon = BusMonitor({1: 1.0})
    for t in (1.0, 2.0, 1.5, 3.0):
        mon.on_frame(1, t)
    assert mon.out_of_order == 1
    s = mon.stats(1)
    assert s.count == 3 and s.min_gap == 1.0 and s.max_gap == 1.0  # 1.5 never became a gap
    mon.on_frame(1, 3.0)  # equal timestamp is accepted: gap 0
    assert mon.stats(1).min_gap == 0.0


def test_monitor_rejects_bad_config():
    with pytest.raises(ValueError):
        BusMonitor({1: 0.0})
    with pytest.raises(ValueError):
        BusMonitor({1: 1.0}, timeout_factor=0)
