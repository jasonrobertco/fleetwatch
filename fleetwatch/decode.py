"""Stage 1: bytes in, structured packets out.

Design notes: docs/DESIGN.md#1-decode
"""
from __future__ import annotations

from dataclasses import dataclass

CCSDS_HEADER_LEN = 6
IDLE_APID = 0x7FF  # 2047 is reserved for idle (filler) packets


@dataclass(frozen=True)
class CcsdsPacket:
    version: int
    packet_type: int  # 0 = telemetry (downlink), 1 = command (uplink)
    has_secondary_header: bool
    apid: int  # 11 bits, identifies the producer on one spacecraft
    sequence_flags: int
    sequence_count: int  # 14 bits, per-APID, wraps at 16384
    payload: bytes


def decode_ccsds_packet(buf: bytes) -> CcsdsPacket:
    """Parse one CCSDS space packet (6-byte primary header + data field).

    Raises ValueError if the buffer is shorter than the header or than the
    length the header claims.
    """
    if len(buf) < CCSDS_HEADER_LEN:
        raise ValueError(f"need {CCSDS_HEADER_LEN} header bytes, got {len(buf)}")
    w0 = int.from_bytes(buf[0:2], "big")
    w1 = int.from_bytes(buf[2:4], "big")
    data_len = int.from_bytes(buf[4:6], "big") + 1  # field stores length - 1
    end = CCSDS_HEADER_LEN + data_len
    if len(buf) < end:
        raise ValueError(
            f"truncated packet: header says {data_len} data bytes, have {len(buf) - CCSDS_HEADER_LEN}"
        )
    return CcsdsPacket(
        version=w0 >> 13,
        packet_type=(w0 >> 12) & 0x1,
        has_secondary_header=bool((w0 >> 11) & 0x1),
        apid=w0 & 0x7FF,
        sequence_flags=w1 >> 14,
        sequence_count=w1 & 0x3FFF,
        payload=bytes(buf[CCSDS_HEADER_LEN:end]),
    )


def encode_ccsds_packet(
    apid: int,
    sequence_count: int,
    payload: bytes,
    packet_type: int = 0,
    sequence_flags: int = 0b11,
) -> bytes:
    """Inverse of decode_ccsds_packet. Used by the simulator and tests."""
    if not 0 <= apid <= 0x7FF:
        raise ValueError(f"apid out of range: {apid}")
    if not payload:
        raise ValueError("CCSDS packets need at least 1 data byte")
    if len(payload) > 0x10000:
        raise ValueError("payload too large for a 16-bit length field")
    w0 = (packet_type << 12) | apid  # version 0, no secondary header
    w1 = (sequence_flags << 14) | (sequence_count & 0x3FFF)
    return (
        w0.to_bytes(2, "big")
        + w1.to_bytes(2, "big")
        + (len(payload) - 1).to_bytes(2, "big")
        + payload
    )


def split_packets(stream: bytes) -> tuple[list[CcsdsPacket], bytes]:
    """Frame a byte stream into packets.

    A socket or file gives you a stream, not messages. Read the header, use the
    length field to find where the packet ends, repeat. Returns the packets and
    any trailing partial packet, which the caller keeps and prepends to the
    next chunk it reads.
    """
    packets: list[CcsdsPacket] = []
    i = 0
    while len(stream) - i >= CCSDS_HEADER_LEN:
        data_len = int.from_bytes(stream[i + 4 : i + 6], "big") + 1
        end = i + CCSDS_HEADER_LEN + data_len
        if end > len(stream):
            break
        packets.append(decode_ccsds_packet(stream[i:end]))
        i = end
    return packets, bytes(stream[i:])


def decode_can_signal(
    data: bytes,
    start_bit: int,
    length: int,
    *,
    scale: float = 1.0,
    offset: float = 0.0,
    signed: bool = False,
    byte_order: str = "little",
) -> float:
    """Pull one signal out of a CAN frame, DBC style.

    physical = raw * scale + offset.

    byte_order="little" (Intel): start_bit is the signal's least significant
    bit, counting from bit 0 of byte 0.

    byte_order="big" (Motorola): start_bit is the signal's most significant
    bit, numbered byte * 8 + bit_in_byte with bit 7 the top of the byte. Walk
    downward through the byte, then jump to bit 7 of the next byte.
    """
    if byte_order not in ("little", "big"):
        raise ValueError(f"byte_order must be 'little' or 'big', got {byte_order!r}")
    if length < 1 or start_bit < 0:
        raise ValueError("signal does not fit in the frame")
    if byte_order == "little":
        if start_bit + length > len(data) * 8:
            raise ValueError("signal does not fit in the frame")
        raw = (int.from_bytes(data, "little") >> start_bit) & ((1 << length) - 1)
    else:
        raw = _motorola_raw(data, start_bit, length)
    if signed and raw & (1 << (length - 1)):
        raw -= 1 << length  # two's complement
    return raw * scale + offset


def _motorola_raw(data: bytes, start_bit: int, length: int) -> int:
    """Collect `length` bits MSB-first following the DBC sawtooth order."""
    byte, bit = divmod(start_bit, 8)
    raw = 0
    for _ in range(length):
        if byte >= len(data):
            raise ValueError("signal does not fit in the frame")
        raw = (raw << 1) | ((data[byte] >> bit) & 1)
        if bit == 0:
            byte, bit = byte + 1, 7  # sawtooth: jump to the top of the next byte
        else:
            bit -= 1
    return raw


# CAN FD payload sizes above 8 bytes are not linear in the 4-bit DLC.
_FD_LENGTHS = (0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64)


def can_fd_dlc_to_len(dlc: int) -> int:
    """Payload bytes for a CAN FD data length code (0-15)."""
    if not 0 <= dlc <= 15:
        raise ValueError(f"DLC out of range: {dlc}")
    return _FD_LENGTHS[dlc]


def len_to_can_fd_dlc(n: int) -> int:
    """Smallest DLC whose frame fits n bytes; the sender pads up to that size."""
    if not 0 <= n <= 64:
        raise ValueError(f"payload length out of range: {n}")
    for dlc, size in enumerate(_FD_LENGTHS):
        if size >= n:
            return dlc
    raise AssertionError("unreachable")
