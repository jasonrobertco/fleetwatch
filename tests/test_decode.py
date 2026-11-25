import pytest

from fleetwatch.decode import (
    can_fd_dlc_to_len,
    len_to_can_fd_dlc,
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


# --- Motorola (big-endian) signals -------------------------------------------

def test_motorola_whole_bytes():
    # start_bit 7 = MSB of byte 0. 12 bits: all of byte 0 (0x12) then the top
    # nibble of byte 1 (0x3 from 0x34): 0x123 = 291.
    assert decode_can_signal(b"\x12\x34", 7, 12, byte_order="big") == 0x123


def test_motorola_crosses_byte_boundary():
    # start_bit 3 = bit 3 of byte 0. 8 bits walk down: byte0 bits 3,2,1,0 then
    # sawtooth to byte1 bits 7,6,5,4.
    #   0x12 = 0001 0010 -> low nibble 0010
    #   0x34 = 0011 0100 -> high nibble 0011
    #   raw = 0010 0011 = 0x23 = 35
    assert decode_can_signal(b"\x12\x34", 3, 8, byte_order="big") == 0x23


def test_motorola_single_byte_and_single_bit():
    assert decode_can_signal(b"\xab", 7, 8, byte_order="big") == 0xAB
    assert decode_can_signal(b"\x04", 2, 1, byte_order="big") == 1
    assert decode_can_signal(b"\x04", 3, 1, byte_order="big") == 0


def test_motorola_signed():
    # 12 bits from start 7 over FF F0 -> 1111 1111 1111 = 0xFFF -> -1.
    assert decode_can_signal(b"\xff\xf0", 7, 12, signed=True, byte_order="big") == -1
    # 80 00 -> 1000 0000 0000 = 0x800 -> -2048 (sign bit set, nothing else).
    assert decode_can_signal(b"\x80\x00", 7, 12, signed=True, byte_order="big") == -2048
    # 7F F0 -> 0111 1111 1111 = 2047, sign bit clear.
    assert decode_can_signal(b"\x7f\xf0", 7, 12, signed=True, byte_order="big") == 2047


def test_motorola_scale_offset():
    # raw 0x0064 = 100 -> 100 * 0.1 - 40 = -30
    assert decode_can_signal(b"\x00\x64", 7, 16, scale=0.1, offset=-40, byte_order="big") == pytest.approx(-30)


def test_motorola_does_not_fit():
    with pytest.raises(ValueError):
        decode_can_signal(b"\x12", 3, 8, byte_order="big")  # needs bits from byte 1
    with pytest.raises(ValueError):
        decode_can_signal(b"\x12", 7, 0, byte_order="big")
    with pytest.raises(ValueError):
        decode_can_signal(b"\x12", 0, 1, byte_order="middle")


def test_intel_and_motorola_differ_on_same_bytes():
    data = b"\x12\x34"
    assert decode_can_signal(data, 0, 16) == 0x3412  # default stays Intel
    assert decode_can_signal(data, 7, 16, byte_order="big") == 0x1234


# --- CAN FD DLC ---------------------------------------------------------------

def test_can_fd_dlc_table():
    assert [can_fd_dlc_to_len(d) for d in range(16)] == [
        0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64]


def test_can_fd_dlc_out_of_range():
    for bad in (-1, 16):
        with pytest.raises(ValueError):
            can_fd_dlc_to_len(bad)
    for bad in (-1, 65):
        with pytest.raises(ValueError):
            len_to_can_fd_dlc(bad)


def test_len_to_dlc_pads_up():
    assert len_to_can_fd_dlc(0) == 0
    assert len_to_can_fd_dlc(8) == 8
    assert len_to_can_fd_dlc(9) == 9      # 9 bytes needs the 12-byte frame
    assert len_to_can_fd_dlc(12) == 9
    assert len_to_can_fd_dlc(13) == 10    # -> 16
    assert len_to_can_fd_dlc(49) == 15    # -> 64
    assert len_to_can_fd_dlc(64) == 15


def test_len_dlc_round_trip_never_truncates():
    for n in range(65):
        assert can_fd_dlc_to_len(len_to_can_fd_dlc(n)) >= n
