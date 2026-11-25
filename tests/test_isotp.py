import pytest

from fleetwatch.isotp import (
    ERR_BAD_FRAME, ERR_INTERRUPTED, ERR_TIMEOUT, ERR_UNEXPECTED_CF, ERR_WRONG_SEQUENCE,
    IsoTpReassembler, build_flow_control, segment,
)


def run(frames, rx=None, dt=0.001):
    rx = rx or IsoTpReassembler()
    out = None
    for i, f in enumerate(frames):
        out = rx.feed(f, i * dt)
    return out, rx


def test_single_frame():
    out, rx = run([bytes([0x03, 0xAA, 0xBB, 0xCC, 0, 0, 0, 0])])
    assert out == b"\xaa\xbb\xcc" and rx.errors == []


def test_single_frame_boundaries():
    assert run([bytes([0x07]) + b"1234567"])[0] == b"1234567"
    assert run([bytes([0x01, 0x55]) + bytes(6)])[0] == b"\x55"
    out, rx = run([bytes(8)])  # length 0 is invalid on classic CAN
    assert out is None and rx.errors == [ERR_BAD_FRAME]
    out, rx = run([bytes([0x08]) + bytes(7)])  # length 8 does not fit an SF
    assert out is None and rx.errors == [ERR_BAD_FRAME]


def test_single_frame_shorter_than_declared():
    out, rx = run([bytes([0x05, 1, 2])])
    assert out is None and rx.errors == [ERR_BAD_FRAME]


def test_multi_frame_round_trip_100_bytes():
    payload = bytes(range(100))
    frames = segment(payload)
    assert frames[0][:2] == bytes([0x10, 100]) and len(frames) == 1 + 14
    out, rx = run(frames)
    assert out == payload and rx.errors == []


def test_round_trip_crossing_sequence_wrap():
    payload = bytes(i % 251 for i in range(200))  # 29 CFs: seq goes 1..15, 0, 1..
    frames = segment(payload)
    seqs = [f[0] & 0xF for f in frames[1:]]
    assert seqs[14] == 15 and seqs[15] == 0 and seqs[16] == 1
    out, rx = run(frames)
    assert out == payload and rx.errors == []


def test_round_trip_sizes_around_boundaries():
    for n in (1, 7, 8, 13, 14, 20, 111, 112, 4095):
        payload = bytes((i * 3) & 0xFF for i in range(n))
        assert run(segment(payload))[0] == payload, n


def test_segment_validation():
    for bad in (0, 4096):
        with pytest.raises(ValueError):
            segment(bytes(bad))


def test_wrong_sequence_aborts_message():
    frames = segment(bytes(range(30)))
    rx = IsoTpReassembler()
    rx.feed(frames[0], 0.0)
    rx.feed(frames[1], 0.001)
    assert rx.feed(frames[3], 0.002) is None  # skipped frames[2]
    assert rx.errors == [ERR_WRONG_SEQUENCE]
    # the late CF is now orphaned, not appended to anything
    assert rx.feed(frames[4], 0.003) is None
    assert rx.errors == [ERR_WRONG_SEQUENCE, ERR_UNEXPECTED_CF]


def test_cf_without_ff_is_ignored_and_counted():
    out, rx = run([bytes([0x21]) + bytes(7)])
    assert out is None and rx.errors == [ERR_UNEXPECTED_CF]
    # and the reassembler still works afterwards
    assert run(segment(b"hello"), rx)[0] == b"hello"


def test_timeout_between_cfs():
    frames = segment(bytes(range(30)))
    rx = IsoTpReassembler(n_cr_timeout=1.0)
    rx.feed(frames[0], 0.0)
    rx.feed(frames[1], 1.0)  # exactly the timeout: still fine
    assert rx.errors == []
    assert rx.feed(frames[2], 2.5) is None  # 1.5 s since the last frame
    assert rx.errors == [ERR_TIMEOUT, ERR_UNEXPECTED_CF]


def test_timeout_then_fresh_message_is_accepted():
    rx = IsoTpReassembler(n_cr_timeout=0.5)
    rx.feed(segment(bytes(range(30)))[0], 0.0)
    assert rx.feed(segment(b"ok")[0], 5.0) == b"ok"
    assert rx.errors == [ERR_TIMEOUT]


def test_new_ff_aborts_old_message_and_starts_new():
    old = segment(bytes(range(40)))
    new_payload = bytes(range(100, 150))
    new = segment(new_payload)
    rx = IsoTpReassembler()
    rx.feed(old[0], 0.0)
    rx.feed(old[1], 0.001)
    out = None
    for i, f in enumerate(new):
        out = rx.feed(f, 0.002 + i * 0.001)
    assert out == new_payload
    assert rx.errors == [ERR_INTERRUPTED]


def test_new_sf_aborts_message_in_progress():
    rx = IsoTpReassembler()
    rx.feed(segment(bytes(range(40)))[0], 0.0)
    assert rx.feed(segment(b"hi")[0], 0.001) == b"hi"
    assert rx.errors == [ERR_INTERRUPTED]


def test_ff_with_short_total_is_rejected():
    out, rx = run([bytes([0x10, 0x05]) + bytes(6)])
    assert out is None and rx.errors == [ERR_BAD_FRAME]


def test_flow_control_frame_ignored_by_receiver():
    rx = IsoTpReassembler()
    assert rx.feed(build_flow_control(), 0.0) is None and rx.errors == []


def test_build_flow_control():
    assert build_flow_control() == bytes([0x30, 0, 0, 0, 0, 0, 0, 0])
    assert build_flow_control(1, 8, 20)[:3] == bytes([0x31, 8, 20])
    assert build_flow_control(2)[0] == 0x32
    for kwargs in ({"status": 3}, {"block_size": 256}, {"st_min": -1}):
        with pytest.raises(ValueError):
            build_flow_control(**kwargs)
