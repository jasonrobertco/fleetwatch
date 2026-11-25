import pytest

from fleetwatch.backpressure import simulate_backpressure

BURST = [10, 10, 10, 0, 0, 0, 0, 0, 0, 0]  # 30 items, consumer handles 4 per tick


def test_under_capacity_no_loss_no_wait():
    st = simulate_backpressure([2] * 5, service_rate=4, maxsize=8)
    assert st.dropped == 0 and st.max_latency_ticks == 0 and st.processed == 10


def test_block_loses_nothing_but_backs_up_upstream():
    st = simulate_backpressure(BURST, service_rate=4, maxsize=8, policy="block")
    assert st.dropped == 0 and st.processed == 30
    assert st.max_queue_depth == 8 and st.max_upstream_backlog > 0
    assert st.max_latency_ticks > 3


def test_drop_policies_bound_memory_and_latency():
    for policy in ("drop_newest", "drop_oldest"):
        st = simulate_backpressure(BURST, service_rate=4, maxsize=8, policy=policy)
        assert st.max_upstream_backlog == 0 and st.max_queue_depth <= 8
        assert st.dropped > 0 and st.processed + st.dropped == st.offered


def test_drop_oldest_keeps_fresher_data_than_drop_newest():
    newest = simulate_backpressure(BURST, 4, 8, "drop_newest")
    oldest = simulate_backpressure(BURST, 4, 8, "drop_oldest")
    assert oldest.max_latency_ticks <= newest.max_latency_ticks


def test_bad_args():
    with pytest.raises(ValueError):
        simulate_backpressure([1], 0, 1)
    with pytest.raises(ValueError):
        simulate_backpressure([1], 1, 1, "yolo")
