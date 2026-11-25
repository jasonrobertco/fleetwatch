from fleetwatch.models import Reading
from fleetwatch.ordering import dedupe, find_sequence_gaps, reorder


def r(src, seq, ts):
    return Reading(src, seq, ts, {})


def test_dedupe_keeps_first_and_counts():
    a, b = r("u1", 1, 1.0), r("u1", 2, 2.0)
    out, dropped = dedupe([a, b, a, a])
    assert out == [a, b] and dropped == 2


def test_dedupe_same_seq_after_wrap_is_not_a_duplicate():
    out, dropped = dedupe([r("u1", 0, 1.0), r("u1", 0, 16385.0)])
    assert len(out) == 2 and dropped == 0


def test_reorder_within_lateness():
    rs = [r("u", 0, 1.0), r("u", 2, 3.0), r("u", 1, 2.0), r("u", 3, 4.0)]
    out, late = reorder(rs, max_lateness=5)
    assert [x.ts for x in out] == [1.0, 2.0, 3.0, 4.0] and late == 0


def test_reorder_drops_too_late():
    rs = [r("u", 0, 1.0), r("u", 1, 10.0), r("u", 2, 20.0), r("u", 3, 2.0)]
    out, late = reorder(rs, max_lateness=5)
    assert [x.ts for x in out] == [1.0, 10.0, 20.0] and late == 1


def test_gaps_basic():
    gaps = find_sequence_gaps([r("u", 0, 0), r("u", 1, 1), r("u", 4, 4)])
    assert len(gaps) == 1 and gaps[0].after_seq == 1 and gaps[0].missing == 2


def test_gaps_wraparound_is_not_loss():
    assert find_sequence_gaps([r("u", 16382, 0), r("u", 16383, 1), r("u", 0, 2), r("u", 1, 3)]) == []


def test_gaps_across_wrap():
    gaps = find_sequence_gaps([r("u", 16382, 0), r("u", 1, 1)])
    assert gaps[0].missing == 2  # 16383 and 0 lost


def test_gaps_ignore_dup_and_late_and_are_per_source():
    rs = [r("a", 5, 0), r("b", 100, 0), r("a", 5, 1), r("a", 6, 2), r("a", 4, 3), r("b", 101, 1)]
    assert find_sequence_gaps(rs) == []
