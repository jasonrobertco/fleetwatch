"""Stage 12: ISO-TP (ISO 15765-2) segmentation over classic 8-byte CAN frames.

Design notes: docs/DESIGN.md#12-iso-tp
"""
from __future__ import annotations

SF, FF, CF, FC = 0, 1, 2, 3  # PCI type: high nibble of the first byte
MAX_LEN = 4095  # 12-bit length field; larger needs the CAN FD escape format
FRAME_LEN = 8

# Error names recorded in IsoTpReassembler.errors
ERR_WRONG_SEQUENCE = "wrong_sequence"
ERR_UNEXPECTED_CF = "unexpected_cf"
ERR_INTERRUPTED = "interrupted"  # new SF/FF while a message was in progress
ERR_TIMEOUT = "timeout"
ERR_BAD_FRAME = "bad_frame"


class IsoTpReassembler:
    """Rebuild one message from SF / FF + CF frames.

    Bus noise is normal, so protocol errors are recorded in `errors` and the
    damaged message is dropped; they do not raise. One bad frame must not
    kill the stream of good ones after it.
    """

    def __init__(self, n_cr_timeout: float = 1.0) -> None:
        self.n_cr_timeout = n_cr_timeout
        self.errors: list[str] = []
        self._buf = bytearray()
        self._total = 0
        self._next_seq = 0
        self._last_ts = 0.0
        self._active = False

    def feed(self, frame: bytes, ts: float) -> bytes | None:
        """Process one CAN frame; return the full payload when one completes."""
        if self._active and ts - self._last_ts > self.n_cr_timeout:
            self._abort(ERR_TIMEOUT)  # then handle this frame as if idle
        if not frame:
            self.errors.append(ERR_BAD_FRAME)
            return None
        kind, low = frame[0] >> 4, frame[0] & 0xF

        if kind == SF:
            if self._active:
                self._abort(ERR_INTERRUPTED)
            if not 1 <= low <= 7 or len(frame) < 1 + low:
                self.errors.append(ERR_BAD_FRAME)
                return None
            return bytes(frame[1 : 1 + low])

        if kind == FF:
            if self._active:
                self._abort(ERR_INTERRUPTED)
            total = (low << 8) | (frame[1] if len(frame) > 1 else 0)
            if len(frame) < FRAME_LEN or total < FRAME_LEN:
                self.errors.append(ERR_BAD_FRAME)  # also rejects the FD escape (length 0)
                return None
            self._buf = bytearray(frame[2:FRAME_LEN])
            self._total = total
            self._next_seq = 1
            self._last_ts = ts
            self._active = True
            return None

        if kind == CF:
            if not self._active:
                self.errors.append(ERR_UNEXPECTED_CF)
                return None
            if low != self._next_seq:
                self._abort(ERR_WRONG_SEQUENCE)
                return None
            # The last frame is usually padded; keep only what the length says.
            self._buf += frame[1 : 1 + self._total - len(self._buf)]
            self._last_ts = ts
            if len(self._buf) >= self._total:
                payload = bytes(self._buf)
                self._reset()
                return payload
            self._next_seq = (self._next_seq + 1) & 0xF  # 15 wraps to 0
            return None

        if kind == FC:
            return None  # flow control is for the sender side; nothing to do here
        self.errors.append(ERR_BAD_FRAME)
        return None

    def _abort(self, reason: str) -> None:
        self.errors.append(reason)
        self._reset()

    def _reset(self) -> None:
        self._buf = bytearray()
        self._active = False


def build_flow_control(status: int = 0, block_size: int = 0, st_min: int = 0) -> bytes:
    """Flow control frame: 3N, block size, STmin.

    status 0 = clear to send, 1 = wait, 2 = overflow. block_size 0 means "send
    everything without asking again". st_min is the minimum gap between CFs
    (0-127 ms, 0xF1-0xF9 = 100-900 us).
    """
    if status not in (0, 1, 2):
        raise ValueError(f"flow status must be 0, 1 or 2, got {status}")
    if not (0 <= block_size <= 0xFF and 0 <= st_min <= 0xFF):
        raise ValueError("block_size and st_min must each fit one byte")
    return bytes([(FC << 4) | status, block_size, st_min]).ljust(FRAME_LEN, b"\x00")


def segment(payload: bytes) -> list[bytes]:
    """Sender side: split a payload into 8-byte frames (last one zero padded)."""
    n = len(payload)
    if not 1 <= n <= MAX_LEN:
        raise ValueError(f"payload must be 1..{MAX_LEN} bytes, got {n}")
    if n <= 7:
        return [(bytes([n]) + payload).ljust(FRAME_LEN, b"\x00")]
    frames = [bytes([(FF << 4) | (n >> 8), n & 0xFF]) + payload[:6]]
    seq = 1
    for i in range(6, n, 7):
        frames.append((bytes([(CF << 4) | seq]) + payload[i : i + 7]).ljust(FRAME_LEN, b"\x00"))
        seq = (seq + 1) & 0xF
    return frames
