import pytest

from fleetwatch.diagnostics import decode_dtc_status, format_dtc, parse_read_dtc_by_status_mask


def test_status_each_bit_alone():
    names = [
        "test_failed", "test_failed_this_operation_cycle", "pending", "confirmed",
        "test_not_completed_since_last_clear", "test_failed_since_last_clear",
        "test_not_completed_this_operation_cycle", "warning_indicator_requested",
    ]
    for bit, name in enumerate(names):
        st = decode_dtc_status(1 << bit)
        assert getattr(st, name) is True
        assert sum(getattr(st, n) for n in names) == 1


def test_status_all_and_none():
    assert not any(vars(decode_dtc_status(0x00)).values())
    assert all(vars(decode_dtc_status(0xFF)).values())


def test_status_typical_active_fault():
    # 0x2F = 0010 1111: failed now, this cycle, pending, confirmed, failed since clear
    st = decode_dtc_status(0x2F)
    assert st.test_failed and st.pending and st.confirmed and st.test_failed_since_last_clear
    assert not st.warning_indicator_requested


def test_status_out_of_range():
    for bad in (-1, 256):
        with pytest.raises(ValueError):
            decode_dtc_status(bad)


def test_format_dtc_systems_and_digits():
    assert format_dtc(0x0123) == "P0123"
    assert format_dtc(0x4123) == "C0123"
    assert format_dtc(0x8123) == "B0123"
    assert format_dtc(0xC123) == "U0123"
    assert format_dtc(0x9234) == "B1234"  # 1001 -> B, first digit 01
    assert format_dtc(0x3FFF) == "P3FFF"
    assert format_dtc(0x0000) == "P0000"
    assert format_dtc(0xFFFF) == "U3FFF"


def test_format_dtc_out_of_range():
    for bad in (-1, 0x10000):
        with pytest.raises(ValueError):
            format_dtc(bad)


def test_parse_two_records():
    resp = bytes([0x59, 0x02, 0xFF,
                  0x01, 0x23, 0x11, 0x2F,
                  0xC1, 0x00, 0x00, 0x08])
    mask, recs = parse_read_dtc_by_status_mask(resp)
    assert mask == 0xFF and len(recs) == 2
    assert recs[0].dtc == 0x012311 and recs[0].code == "P0123"
    assert recs[0].status.confirmed and recs[0].status.test_failed
    assert recs[1].code == "U0100" and recs[1].status.confirmed and not recs[1].status.test_failed


def test_parse_no_dtcs():
    assert parse_read_dtc_by_status_mask(bytes([0x59, 0x02, 0x09])) == (0x09, [])


def test_parse_truncated_record_raises():
    full = bytes([0x59, 0x02, 0xFF, 0x01, 0x23, 0x11, 0x2F])
    for cut in (1, 2, 3):
        with pytest.raises(ValueError, match="truncated"):
            parse_read_dtc_by_status_mask(full[:-cut])


def test_parse_wrong_header_or_too_short():
    with pytest.raises(ValueError):
        parse_read_dtc_by_status_mask(b"\x59\x02")
    with pytest.raises(ValueError):
        parse_read_dtc_by_status_mask(bytes([0x7F, 0x19, 0x12]))
    with pytest.raises(ValueError):
        parse_read_dtc_by_status_mask(bytes([0x59, 0x01, 0xFF]))
