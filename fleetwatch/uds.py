"""Stage 13: UDS (ISO 14229) responses and SecurityAccess seed/key.

Design notes: docs/DESIGN.md#13-uds
"""
from __future__ import annotations

import hashlib
import hmac
import secrets
from dataclasses import dataclass

NEGATIVE_RESPONSE_SID = 0x7F
NRC_INVALID_KEY = 0x35
NRC_EXCEEDED_ATTEMPTS = 0x36
NRC_DELAY_NOT_EXPIRED = 0x37
NRC_REQUEST_SEQUENCE_ERROR = 0x24
NRC_RESPONSE_PENDING = 0x78

NRC_NAMES = {
    0x10: "generalReject",
    0x11: "serviceNotSupported",
    0x12: "subFunctionNotSupported",
    0x13: "incorrectMessageLengthOrInvalidFormat",
    0x22: "conditionsNotCorrect",
    0x24: "requestSequenceError",
    0x31: "requestOutOfRange",
    0x33: "securityAccessDenied",
    0x35: "invalidKey",
    0x36: "exceededNumberOfAttempts",
    0x37: "requiredTimeDelayNotExpired",
    0x78: "requestCorrectlyReceivedResponsePending",
}


@dataclass(frozen=True)
class UdsResponse:
    positive: bool
    service: int  # the *request* SID this answers
    data: bytes = b""  # positive: bytes after the response SID
    nrc: int | None = None  # negative only
    nrc_name: str | None = None

    @property
    def keep_waiting(self) -> bool:
        """NRC 0x78: the ECU accepted the request and is still working on it."""
        return self.nrc == NRC_RESPONSE_PENDING

    @property
    def is_failure(self) -> bool:
        return not self.positive and not self.keep_waiting


def parse_uds_response(data: bytes) -> UdsResponse:
    """Positive response: SID + 0x40 then data. Negative: 7F, request SID, NRC."""
    if not data:
        raise ValueError("empty UDS response")
    if data[0] == NEGATIVE_RESPONSE_SID:
        if len(data) != 3:
            raise ValueError(f"negative response must be 3 bytes, got {len(data)}")
        nrc = data[2]
        return UdsResponse(False, data[1], b"", nrc, NRC_NAMES.get(nrc, f"unknown(0x{nrc:02X})"))
    if data[0] < 0x40:
        raise ValueError(f"0x{data[0]:02X} is a request SID, not a response")
    return UdsResponse(True, data[0] - 0x40, bytes(data[1:]))


def compute_key(seed: bytes, secret: bytes) -> bytes:
    """Key for a seed: 4 bytes of HMAC-SHA256(secret, seed).

    Real ECUs use OEM-specific algorithms (often weak and sometimes fixed XOR
    tricks); HMAC is the sound stand-in available in the standard library.
    """
    return hmac.new(secret, seed, hashlib.sha256).digest()[:4]


class SecurityAccessServer:
    """ECU side of service 0x27: prove you know the secret to unlock a level.

    Simplifications: one attempt counter for all levels, and request_seed is
    not blocked during a lockout (send_key is where it is enforced).
    """

    def __init__(self, secret: bytes, max_attempts: int = 3, lockout_s: float = 10.0) -> None:
        self._secret = secret
        self.max_attempts = max_attempts
        self.lockout_s = lockout_s
        self.unlocked: set[int] = set()
        self._seeds: dict[int, bytes] = {}
        self._failures = 0
        self._locked_until = 0.0

    def request_seed(self, level: int) -> bytes:
        """Fresh random seed; replaces any earlier outstanding seed for the level."""
        seed = secrets.token_bytes(4)
        self._seeds[level] = seed
        return seed

    def send_key(self, level: int, key: bytes, now: float) -> int | None:
        """Check a key. Returns None on success, otherwise the NRC to send back."""
        if self._locked_until:
            if now < self._locked_until:
                self._seeds.pop(level, None)
                return NRC_DELAY_NOT_EXPIRED
            self._locked_until = 0.0  # delay served: allow a fresh set of attempts
            self._failures = 0
        seed = self._seeds.pop(level, None)  # single use, even if the key is wrong
        if seed is None:
            return NRC_REQUEST_SEQUENCE_ERROR
        if hmac.compare_digest(key, compute_key(seed, self._secret)):
            self._failures = 0
            self.unlocked.add(level)
            return None
        self._failures += 1
        if self._failures >= self.max_attempts:
            self._locked_until = now + self.lockout_s
            return NRC_EXCEEDED_ATTEMPTS
        return NRC_INVALID_KEY
