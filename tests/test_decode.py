import pytest

from fleetwatch.decode import (
    decode_can_signal,
    decode_ccsds_packet,
    encode_ccsds_packet,
    split_packets,
)


def test_ccsds_round_trip():
    raw = encode_ccsds_packet(apid=0x123, sequence_count=16383, payload=b"\x01\x02\x03")
    p = decode_ccsds_packet(raw)
    assert (p.version, p.packet_type, p.apid, p.sequence_count) == (0, 0, 0x123, 16383)
    assert p.sequence_flags == 0b11
    assert p.payload == b"\x01\x02\x03"


def test_ccsds_known_bytes():
    # version 0, type 1 (command), sec hdr 1, APID 0x7FF / flags 01, count 5 / length field 0 -> 1 byte
    p = decode_ccsds_packet(bytes([0x1F, 0xFF, 0x40, 0x05, 0x00, 0x00, 0xAA]))
    assert p.packet_type == 1 and p.has_secondary_header and p.apid == 0x7FF
    assert p.sequence_flags == 1 and p.sequence_count == 5 and p.payload == b"\xaa"


def test_ccsds_truncated():
    raw = encode_ccsds_packet(1, 0, b"abcd")
    with pytest.raises(ValueError):
        decode_ccsds_packet(raw[:-1])
    with pytest.raises(ValueError):
        decode_ccsds_packet(raw[:4])


def test_split_packets_keeps_partial_tail():
    a = encode_ccsds_packet(1, 0, b"aa")
    b = encode_ccsds_packet(2, 1, b"bbbb")
    stream = a + b + b[:5]
    packets, rest = split_packets(stream)
    assert [p.apid for p in packets] == [1, 2]
    assert rest == b[:5]
    # feeding the remainder plus the rest of the packet completes it
    packets2, rest2 = split_packets(rest + b[5:])
    assert [p.apid for p in packets2] == [2] and rest2 == b""


def test_can_signal_unsigned_scaled():
    # 16-bit signal at bit 8: bytes 1..2 little endian = 0x0190 = 400 -> 400 * 0.1 - 40 = 0.0
    data = bytes([0x00, 0x90, 0x01, 0, 0, 0, 0, 0])
    assert decode_can_signal(data, 8, 16, scale=0.1, offset=-40) == pytest.approx(0.0)


def test_can_signal_signed_and_unaligned():
    # 4-bit signal at bit 2 holding 0b1110 = -2 signed
    data = bytes([0b0011_1000])
    assert decode_can_signal(data, 2, 4, signed=True) == -2
    assert decode_can_signal(data, 2, 4) == 14


def test_can_signal_out_of_frame():
    with pytest.raises(ValueError):
        decode_can_signal(bytes(8), 60, 8)
