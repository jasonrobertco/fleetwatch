"""Stage 8: checksums that catch accidental corruption.

Design notes: docs/DESIGN.md#8-crc
"""
from __future__ import annotations


def crc8_sae_j1850(data: bytes) -> int:
    """CRC-8/SAE-J1850: poly 0x1D, init 0xFF, xorout 0xFF, no reflection.

    Bitwise on purpose: one shift and one conditional xor per bit is the whole
    algorithm. A 256-entry table is the same math, precomputed.
    """
    crc = 0xFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1D) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc ^ 0xFF


def crc16_ccitt(data: bytes) -> int:
    """CRC-16/CCITT-FALSE: poly 0x1021, init 0xFFFF, no reflection, xorout 0."""
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def verify_crc8(frame: bytes) -> bool:
    """True if the last byte of `frame` is the CRC-8 of the bytes before it."""
    if len(frame) < 1:
        raise ValueError("need at least the CRC byte")
    return crc8_sae_j1850(frame[:-1]) == frame[-1]
