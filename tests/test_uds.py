import pytest

from fleetwatch.uds import (
    NRC_DELAY_NOT_EXPIRED, NRC_EXCEEDED_ATTEMPTS, NRC_INVALID_KEY, NRC_NAMES,
    NRC_REQUEST_SEQUENCE_ERROR, SecurityAccessServer, compute_key, parse_uds_response,
)

SECRET = b"ecu-secret"


def test_positive_response():
    r = parse_uds_response(bytes([0x62, 0xF1, 0x90, 0x41]))  # 0x22 ReadDataByIdentifier
    assert r.positive and r.service == 0x22 and r.data == b"\xf1\x90A"
    assert r.nrc is None and not r.is_failure and not r.keep_waiting


def test_positive_with_no_data():
    r = parse_uds_response(bytes([0x50]))  # 0x10 DiagnosticSessionControl, SID alone
    assert r.positive and r.service == 0x10 and r.data == b""


def test_negative_response_names():
    r = parse_uds_response(bytes([0x7F, 0x27, 0x35]))
    assert not r.positive and r.service == 0x27 and r.nrc == 0x35
    assert r.nrc_name == "invalidKey" and r.is_failure and not r.keep_waiting


def test_every_listed_nrc_has_a_name():
    for code in (0x10, 0x11, 0x12, 0x13, 0x22, 0x31, 0x33, 0x35, 0x36, 0x37, 0x78):
        assert code in NRC_NAMES
        assert parse_uds_response(bytes([0x7F, 0x22, code])).nrc_name == NRC_NAMES[code]


def test_response_pending_is_keep_waiting_not_failure():
    r = parse_uds_response(bytes([0x7F, 0x31, 0x78]))
    assert r.keep_waiting and not r.is_failure and not r.positive


def test_unknown_nrc():
    assert parse_uds_response(bytes([0x7F, 0x22, 0xAB])).nrc_name == "unknown(0xAB)"


def test_malformed_responses():
    for bad in (b"", bytes([0x7F, 0x22]), bytes([0x7F, 0x22, 0x10, 0x00]), bytes([0x22, 0xF1])):
        with pytest.raises(ValueError):
            parse_uds_response(bad)


def test_compute_key_deterministic_and_secret_dependent():
    assert compute_key(b"\x01\x02\x03\x04", SECRET) == compute_key(b"\x01\x02\x03\x04", SECRET)
    assert len(compute_key(b"\x01\x02\x03\x04", SECRET)) == 4
    assert compute_key(b"\x01\x02\x03\x04", SECRET) != compute_key(b"\x01\x02\x03\x04", b"other")
    assert compute_key(b"\x01\x02\x03\x04", SECRET) != compute_key(b"\x01\x02\x03\x05", SECRET)


def test_unlock_happy_path():
    srv = SecurityAccessServer(SECRET)
    seed = srv.request_seed(1)
    assert len(seed) == 4
    assert srv.send_key(1, compute_key(seed, SECRET), now=0.0) is None
    assert 1 in srv.unlocked


def test_seeds_are_random():
    srv = SecurityAccessServer(SECRET)
    assert len({srv.request_seed(1) for _ in range(20)}) > 1


def test_wrong_key_rejected():
    srv = SecurityAccessServer(SECRET)
    srv.request_seed(1)
    assert srv.send_key(1, b"\x00\x00\x00\x00", 0.0) == NRC_INVALID_KEY
    assert 1 not in srv.unlocked


def test_seed_is_single_use():
    srv = SecurityAccessServer(SECRET)
    seed = srv.request_seed(1)
    key = compute_key(seed, SECRET)
    assert srv.send_key(1, key, 0.0) is None
    assert srv.send_key(1, key, 0.1) == NRC_REQUEST_SEQUENCE_ERROR  # replay of the same key


def test_wrong_key_burns_the_seed():
    srv = SecurityAccessServer(SECRET)
    seed = srv.request_seed(1)
    bad = bytes(4) if compute_key(seed, SECRET) != bytes(4) else b"\x01" * 4
    assert srv.send_key(1, bad, 0.0) == NRC_INVALID_KEY
    assert srv.send_key(1, compute_key(seed, SECRET), 0.1) == NRC_REQUEST_SEQUENCE_ERROR


def test_key_without_seed():
    assert SecurityAccessServer(SECRET).send_key(1, bytes(4), 0.0) == NRC_REQUEST_SEQUENCE_ERROR


def fail_once(srv, now):
    seed = srv.request_seed(1)
    bad = b"\x00" * 4 if compute_key(seed, SECRET) != b"\x00" * 4 else b"\x01" * 4
    return srv.send_key(1, bad, now)


def test_lockout_after_three_failures():
    srv = SecurityAccessServer(SECRET, max_attempts=3, lockout_s=10.0)
    assert fail_once(srv, 0.0) == NRC_INVALID_KEY
    assert fail_once(srv, 1.0) == NRC_INVALID_KEY
    assert fail_once(srv, 2.0) == NRC_EXCEEDED_ATTEMPTS
    # even a correct key is refused until the delay has passed
    seed = srv.request_seed(1)
    assert srv.send_key(1, compute_key(seed, SECRET), 5.0) == NRC_DELAY_NOT_EXPIRED
    seed = srv.request_seed(1)
    assert srv.send_key(1, compute_key(seed, SECRET), 11.9) == NRC_DELAY_NOT_EXPIRED
    assert 1 not in srv.unlocked


def test_lockout_expires_and_counter_resets():
    srv = SecurityAccessServer(SECRET, max_attempts=3, lockout_s=10.0)
    for t in (0.0, 1.0, 2.0):
        fail_once(srv, t)
    seed = srv.request_seed(1)
    assert srv.send_key(1, compute_key(seed, SECRET), 12.0) is None  # delay over (2.0 + 10.0)
    assert 1 in srv.unlocked


def test_success_resets_failure_count():
    srv = SecurityAccessServer(SECRET)
    fail_once(srv, 0.0)
    fail_once(srv, 1.0)
    seed = srv.request_seed(1)
    assert srv.send_key(1, compute_key(seed, SECRET), 2.0) is None
    assert fail_once(srv, 3.0) == NRC_INVALID_KEY  # count started over
    assert fail_once(srv, 4.0) == NRC_INVALID_KEY
