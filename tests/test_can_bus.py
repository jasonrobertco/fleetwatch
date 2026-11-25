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
