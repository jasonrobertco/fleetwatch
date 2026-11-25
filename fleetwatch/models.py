"""Shared record types passed between pipeline stages."""
from __future__ import annotations

from dataclasses import dataclass


@dataclass(frozen=True)
class Reading:
    """One decoded telemetry sample from one unit.

    seq is the unit's packet sequence counter (wraps at 2**14 for CCSDS).
    ts is event time: when the unit took the sample, not when we received it.
    """

    source: str
    seq: int
    ts: float
    channels: dict[str, float]


@dataclass(frozen=True)
class Event:
    """Something worth counting: a limit violation, a lost packet run, a silence."""

    source: str
    ts: float
    code: str
    severity: int  # 0 info, 1 warning, 2 critical
