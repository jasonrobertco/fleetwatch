import pytest

from fleetwatch.secoc import SecOcReceiver, SecOcResult, SecOcSender

KEY = b"k" * 16
OK, MAC_FAIL, REPLAY, OOW = (SecOcResult.OK, SecOcResult.MAC_FAIL, SecOcResult.REPLAY,
                             SecOcResult.OUT_OF_WINDOW)


def pair(window=16, **kw):
    return SecOcSender(KEY, 0x123, **kw), SecOcReceiver(KEY, 0x123, acceptance_window=window, **kw)


def test_happy_path():
    tx, rx = pair()
    for i in range(5):
        pdu = tx.protect(bytes([i, 0xAA]))
        assert len(pdu) == 2 + 1 + 3  # payload + 8-bit freshness + 24-bit MAC
        assert rx.verify(pdu) is OK
        assert rx.payload(pdu) == bytes([i, 0xAA])
    assert rx.latest == 5


def test_replay_of_old_frame_rejected():
    tx, rx = pair()
    f1, f2 = tx.protect(b"a"), tx.protect(b"b")
    assert rx.verify(f1) is OK and rx.verify(f2) is OK
    assert rx.verify(f1) is REPLAY
    assert rx.verify(f2) is REPLAY  # the very same frame twice
    assert rx.latest == 2


def test_tampered_payload_rejected_and_counter_not_advanced():
    tx, rx = pair()
    good = tx.protect(b"\x10\x20")
    bad = bytes([good[0] ^ 0x01]) + good[1:]
    assert rx.verify(bad) is MAC_FAIL
    assert rx.latest == 0
    assert rx.verify(good) is OK  # the genuine frame still works afterwards


def test_tampered_mac_and_wrong_key_and_wrong_data_id():
    tx, rx = pair()
    good = tx.protect(b"x")
    assert rx.verify(good[:-1] + bytes([good[-1] ^ 0xFF])) is MAC_FAIL
    assert SecOcReceiver(b"z" * 16, 0x123).verify(good) is MAC_FAIL
    assert SecOcReceiver(KEY, 0x124).verify(good) is MAC_FAIL
    assert rx.latest == 0


def test_truncated_counter_wraps():
    tx, rx = pair()
    for _ in range(600):  # 8-bit counter wraps twice
        assert rx.verify(tx.protect(b"p")) is OK
    assert rx.latest == 600
    pdu = tx.protect(b"p")
    assert pdu[-4] == 601 % 256  # only the low byte is on the wire
    assert rx.verify(pdu) is OK


def test_wrap_boundary_255_to_0():
    tx, rx = pair()
    for _ in range(255):
        rx.verify(tx.protect(b"p"))
    assert rx.latest == 255
    wrap = tx.protect(b"p")  # freshness 256 -> low byte 0
    assert wrap[-4] == 0 and rx.verify(wrap) is OK and rx.latest == 256


def test_replay_after_wrap_still_rejected():
    tx, rx = pair()
    frames = [tx.protect(b"p") for _ in range(260)]
    for f in frames:
        assert rx.verify(f) is OK
    assert rx.verify(frames[3]) is REPLAY  # freshness 4, latest 260
    assert rx.verify(frames[259]) is REPLAY
    assert rx.verify(frames[200]) is REPLAY  # previous epoch (freshness 201)
    # from more than one epoch back it cannot be named, but it is still rejected
    for _ in range(300):
        rx.verify(tx.protect(b"p"))
    assert rx.verify(frames[3]) is not OK


def test_lost_frames_within_window_accepted():
    tx, rx = pair(window=10)
    rx.verify(tx.protect(b"a"))
    for _ in range(9):
        tx.protect(b"lost")
    assert rx.verify(tx.protect(b"b")) is OK  # gap of exactly 10: boundary, accepted
    assert rx.latest == 11


def test_beyond_window_rejected_until_resync():
    tx, rx = pair(window=10)
    rx.verify(tx.protect(b"a"))
    for _ in range(10):
        tx.protect(b"lost")
    assert rx.verify(tx.protect(b"b")) is OOW  # gap of 11
    assert rx.verify(tx.protect(b"c")) is OOW  # and it stays stuck
    assert rx.latest == 1
    freshness, tag = tx.resync_message()
    assert rx.resync(freshness, tag) is True and rx.latest == tx.counter
    assert rx.verify(tx.protect(b"d")) is OK


def test_resync_rejects_bad_tag_and_stale_counter():
    tx, rx = pair()
    for _ in range(5):
        rx.verify(tx.protect(b"a"))
    old = tx.resync_message()  # counter 5
    for _ in range(5):
        rx.verify(tx.protect(b"a"))
    assert rx.resync(*old) is False  # authentic but older than latest (10)
    assert rx.resync(100, b"\x00" * 32) is False
    assert rx.latest == 10


def test_wider_freshness_and_mac():
    tx, rx = pair(fv_bits=16, mac_bits=64)
    pdu = tx.protect(b"abc")
    assert len(pdu) == 3 + 2 + 8 and rx.verify(pdu) is OK


def test_bad_configuration_and_short_pdu():
    with pytest.raises(ValueError):
        SecOcSender(KEY, 1, fv_bits=7)
    with pytest.raises(ValueError):
        SecOcReceiver(KEY, 1, mac_bits=0)
    _, rx = pair()
    with pytest.raises(ValueError):
        rx.verify(b"\x00\x01")
