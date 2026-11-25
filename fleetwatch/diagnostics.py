"""Stage 11: reading fault codes (DTCs) from an ECU over UDS.

Design notes: docs/DESIGN.md#11-dtc-status
"""
from __future__ import annotations

from dataclasses import dataclass

READ_DTC_RESPONSE_SID = 0x59  # request 0x19 + 0x40
SUB_REPORT_BY_STATUS_MASK = 0x02
_RECORD_LEN = 4  # 3-byte DTC + 1 status byte


@dataclass(frozen=True)
class DtcStatus:
    """ISO 14229 statusOfDTC byte, one field per bit (bit 0 first)."""

    test_failed: bool
    test_failed_this_operation_cycle: bool
    pending: bool
    confirmed: bool
    test_not_completed_since_last_clear: bool
    test_failed_since_last_clear: bool
    test_not_completed_this_operation_cycle: bool
    warning_indicator_requested: bool


@dataclass(frozen=True)
class DtcRecord:
    dtc: int  # 24 bits: 2-byte fault code then 1-byte failure type
    status: DtcStatus

    @property
    def code(self) -> str:
        return format_dtc(self.dtc >> 8)


def decode_dtc_status(byte: int) -> DtcStatus:
    """Split a status byte into its eight flags."""
    if not 0 <= byte <= 0xFF:
        raise ValueError(f"status must be one byte, got {byte}")
    return DtcStatus(*(bool(byte >> bit & 1) for bit in range(8)))


def format_dtc(code: int) -> str:
    """16-bit fault code -> 'P0123' style.

    Top 2 bits pick the system (00 P powertrain, 01 C chassis, 10 B body,
    11 U network), next 2 bits are the first digit (0-3), then 3 hex digits.
    """
    if not 0 <= code <= 0xFFFF:
        raise ValueError(f"DTC code must fit 16 bits, got {code}")
    return "PCBU"[code >> 14] + f"{code >> 12 & 0x3}{code & 0xFFF:03X}"


def parse_read_dtc_by_status_mask(response: bytes) -> tuple[int, list[DtcRecord]]:
    """Parse a positive response to UDS 0x19 sub-function 0x02.

    Layout: 59 02 <availabilityMask> then repeated (DTC high, DTC mid,
    DTC low/failure type, status). Returns (availability_mask, records).
    A partial trailing record raises: guessing at the missing bytes would
    report a wrong fault code.
    """
    if len(response) < 3:
        raise ValueError("response too short for header + availability mask")
    if response[0] != READ_DTC_RESPONSE_SID or response[1] != SUB_REPORT_BY_STATUS_MASK:
        raise ValueError(f"not a 0x19 0x02 positive response: {response[:2].hex()}")
    body = response[3:]
    if len(body) % _RECORD_LEN:
        raise ValueError(f"truncated DTC record: {len(body) % _RECORD_LEN} stray bytes")
    records = [
        DtcRecord(int.from_bytes(body[i : i + 3], "big"), decode_dtc_status(body[i + 3]))
        for i in range(0, len(body), _RECORD_LEN)
    ]
    return response[2], records
