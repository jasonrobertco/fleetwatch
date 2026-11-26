"""Minimal DBC reader: BO_ (message) and SG_ (signal) lines, plus decoding.

Design notes: docs/DESIGN.md#16-dbc-as-the-single-source-of-truth
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field

from .decode import decode_can_signal

_BO = re.compile(r"^BO_\s+(\d+)\s+(\w+)\s*:\s*(\d+)\s+(\w+)")
_SG = re.compile(
    r"^\s*SG_\s+(\w+)\s*(\w*)\s*:\s*(\d+)\|(\d+)@([01])([+-])\s*"
    r"\(\s*([^,\s]+)\s*,\s*([^)\s]+)\s*\)\s*"
    r"\[\s*([^|\s]+)\s*\|\s*([^\]\s]+)\s*\]\s*\"([^\"]*)\"\s*(.*)$"
)
_VAL = re.compile(r"^VAL_\s+(\d+)\s+(\w+)\s+(.*?)\s*;\s*$")
_VAL_ENTRY = re.compile(r'(-?\d+)\s+"([^"]*)"')
_EXTENDED_FLAG = 0x80000000


@dataclass(frozen=True)
class Signal:
    name: str
    start_bit: int
    length: int
    byte_order: str  # "little" (Intel, @1) or "big" (Motorola, @0)
    signed: bool
    scale: float
    offset: float
    minimum: float
    maximum: float
    unit: str
    receivers: tuple[str, ...]


@dataclass(frozen=True)
class Message:
    can_id: int
    name: str
    dlc: int
    sender: str
    signals: tuple[Signal, ...]


@dataclass(frozen=True)
class Database:
    messages: tuple[Message, ...]
    # VAL_ tables: (CAN id, signal name) -> {raw value: label}
    value_tables: dict[tuple[int, str], dict[int, str]] = field(default_factory=dict)

    def by_id(self, can_id: int) -> Message:
        for m in self.messages:
            if m.can_id == can_id:
                return m
        raise KeyError(f"no message with id 0x{can_id:X}")

    def by_name(self, name: str) -> Message:
        for m in self.messages:
            if m.name == name:
                return m
        raise KeyError(f"no message named {name!r}")


def parse_dbc(text: str) -> Database:
    """Parse BO_, SG_ and VAL_ lines; every other DBC keyword is ignored.

    Extended-ID messages have bit 31 set in the DBC; it is stripped, so IDs are
    the plain 11- or 29-bit values. Multiplexed signals are rejected rather
    than decoded wrongly.
    """
    messages: list[Message] = []
    value_tables: dict[tuple[int, str], dict[int, str]] = {}
    current: dict | None = None

    def close() -> None:
        if current is not None:
            messages.append(Message(current["id"], current["name"], current["dlc"],
                                    current["sender"], tuple(current["signals"])))

    for line in text.splitlines():
        m = _BO.match(line)
        if m:
            close()
            current = {"id": int(m[1]) & ~_EXTENDED_FLAG, "name": m[2], "dlc": int(m[3]),
                       "sender": m[4], "signals": []}
            continue
        v = _VAL.match(line)
        if v:
            entries = _VAL_ENTRY.findall(v[3])
            if not entries:
                raise ValueError(f"empty value table: {line!r}")
            table = {int(raw): label for raw, label in entries}
            if len(table) != len(entries):
                raise ValueError(f"duplicate raw value in value table: {line!r}")
            value_tables[(int(v[1]) & ~_EXTENDED_FLAG, v[2])] = table
            continue
        if line.startswith("VAL_ "):
            raise ValueError(f"unparseable value table: {line!r}")
        s = _SG.match(line)
        if s:
            if current is None:
                raise ValueError(f"SG_ outside a BO_: {line!r}")
            if s[2]:
                raise ValueError(f"multiplexed signal not supported: {line!r}")
            current["signals"].append(Signal(
                name=s[1], start_bit=int(s[3]), length=int(s[4]),
                byte_order="little" if s[5] == "1" else "big", signed=s[6] == "-",
                scale=float(s[7]), offset=float(s[8]),
                minimum=float(s[9]), maximum=float(s[10]), unit=s[11],
                receivers=tuple(r for r in re.split(r"[,\s]+", s[12].strip()) if r),
            ))
        elif line.strip().startswith("SG_"):
            raise ValueError(f"unparseable signal line: {line!r}")
    close()
    return Database(tuple(messages), value_tables)


def load_dbc(path: str) -> Database:
    with open(path, encoding="utf-8") as f:
        return parse_dbc(f.read())


def decode_message(db: Database, can_id: int, data: bytes) -> dict[str, float]:
    """Decode every signal of a message into physical values.

    Bit extraction is decode_can_signal's. Signals with scale 1 and offset 0
    come back as exact ints, so 64-bit timestamps do not lose precision in a float.
    Raises KeyError for an unknown ID and ValueError if data is shorter than the DLC.
    """
    msg = db.by_id(can_id)
    if len(data) < msg.dlc:
        raise ValueError(f"{msg.name} needs {msg.dlc} bytes, got {len(data)}")
    out: dict[str, float] = {}
    for sig in msg.signals:
        exact = sig.scale == 1.0 and sig.offset == 0.0
        out[sig.name] = decode_can_signal(
            data, sig.start_bit, sig.length,
            scale=int(sig.scale) if exact else sig.scale,
            offset=int(sig.offset) if exact else sig.offset,
            signed=sig.signed, byte_order=sig.byte_order,
        )
    return out
