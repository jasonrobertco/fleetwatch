"""Stage 14: authenticated, replay-protected messages in the style of AUTOSAR SecOC.

Design notes: docs/DESIGN.md#14-secoc

Real SecOC uses CMAC-AES-128; the standard library has no AES, so HMAC-SHA256
(truncated) stands in. The structure (truncated freshness on the wire, full
freshness in the MAC) is the same.
"""
from __future__ import annotations

import enum
import hashlib
import hmac


class SecOcResult(enum.Enum):
    OK = "ok"
    MAC_FAIL = "mac_fail"  # forged, corrupted, or wrong key / data id
    REPLAY = "replay"  # authentic, but freshness is not newer than the last accepted
    OUT_OF_WINDOW = "out_of_window"  # too far ahead: receiver cannot trust its guess


def _mac(key: bytes, data_id: int, payload: bytes, freshness: int, mac_bytes: int) -> bytes:
    """Truncated MAC over data_id || payload || 64-bit freshness.

    Binding the data id stops a valid frame from one message being replayed as
    another; the full freshness (not the truncated one) is what makes each MAC unique.
    """
    msg = data_id.to_bytes(2, "big") + payload + freshness.to_bytes(8, "big")
    return hmac.new(key, msg, hashlib.sha256).digest()[:mac_bytes]


def _resync_tag(key: bytes, data_id: int, freshness: int) -> bytes:
    # A distinct prefix keeps this tag from ever equalling a data-frame MAC.
    msg = b"RESYNC" + data_id.to_bytes(2, "big") + freshness.to_bytes(8, "big")
    return hmac.new(key, msg, hashlib.sha256).digest()


def _check_bits(fv_bits: int, mac_bits: int) -> tuple[int, int]:
    if fv_bits % 8 or mac_bits % 8 or not 8 <= fv_bits <= 64 or not 8 <= mac_bits <= 256:
        raise ValueError("fv_bits and mac_bits must be whole bytes (fv 8..64, mac 8..256)")
    return fv_bits // 8, mac_bits // 8


class SecOcSender:
    def __init__(self, key: bytes, data_id: int, fv_bits: int = 8, mac_bits: int = 24) -> None:
        self._fv_bytes, self._mac_bytes = _check_bits(fv_bits, mac_bits)
        self._key = key
        self.data_id = data_id
        self.fv_bits = fv_bits
        self.counter = 0  # full freshness of the last frame sent

    def protect(self, payload: bytes) -> bytes:
        """payload || truncated freshness || truncated MAC."""
        self.counter += 1
        fv = (self.counter & ((1 << self.fv_bits) - 1)).to_bytes(self._fv_bytes, "big")
        mac = _mac(self._key, self.data_id, payload, self.counter, self._mac_bytes)
        return payload + fv + mac

    def resync_message(self) -> tuple[int, bytes]:
        """(full freshness, tag): lets a receiver that lost track catch up."""
        return self.counter, _resync_tag(self._key, self.data_id, self.counter)


class SecOcReceiver:
    def __init__(self, key: bytes, data_id: int, fv_bits: int = 8, mac_bits: int = 24,
                 acceptance_window: int = 16) -> None:
        self._fv_bytes, self._mac_bytes = _check_bits(fv_bits, mac_bits)
        self._key = key
        self.data_id = data_id
        self.fv_bits = fv_bits
        self.window = acceptance_window
        self.latest = 0  # full freshness of the last accepted frame

    def payload(self, secured_pdu: bytes) -> bytes:
        """The application data inside a PDU. Only trust it after verify() says OK."""
        return secured_pdu[: len(secured_pdu) - self._fv_bytes - self._mac_bytes]

    def verify(self, secured_pdu: bytes) -> SecOcResult:
        tail = self._fv_bytes + self._mac_bytes
        if len(secured_pdu) < tail:
            raise ValueError(f"PDU shorter than freshness + MAC ({tail} bytes)")
        payload = self.payload(secured_pdu)
        trunc = int.from_bytes(secured_pdu[len(payload) : len(payload) + self._fv_bytes], "big")
        mac = secured_pdu[len(payload) + self._fv_bytes :]

        # Rebuild the full counter: keep our high bits, take the frame's low bits.
        span = 1 << self.fv_bits
        candidate = (self.latest & ~(span - 1)) | trunc
        # Authentic but not newer than what we accepted: an old frame replayed.
        # Only this epoch and the previous one are checked (the low bits could
        # belong to either); older replays fall through to OUT_OF_WINDOW below,
        # which still rejects them, just without the precise name.
        for old in (candidate, candidate - span):
            if 0 < old <= self.latest and self._mac_ok(payload, old, mac):
                return SecOcResult.REPLAY
        if candidate <= self.latest:
            candidate += span  # the low bits wrapped since the last accepted frame
        if candidate - self.latest > self.window:
            return SecOcResult.OUT_OF_WINDOW
        if not self._mac_ok(payload, candidate, mac):
            return SecOcResult.MAC_FAIL
        self.latest = candidate  # only a verified frame moves the counter
        return SecOcResult.OK

    def resync(self, full_freshness: int, auth_tag: bytes) -> bool:
        """Jump to a sender's full counter, if the tag proves it came from the sender.

        Must move forward: otherwise an old resync message would roll the counter back.
        """
        expected = _resync_tag(self._key, self.data_id, full_freshness)
        if not hmac.compare_digest(auth_tag, expected) or full_freshness <= self.latest:
            return False
        self.latest = full_freshness
        return True

    def _mac_ok(self, payload: bytes, freshness: int, mac: bytes) -> bool:
        return hmac.compare_digest(mac, _mac(self._key, self.data_id, payload, freshness, self._mac_bytes))
