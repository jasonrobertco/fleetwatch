"""Stage 3a: limit checking with debounce, so one noisy sample doesn't page anyone.

Design notes: docs/DESIGN.md#3-limits
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Iterable

from .models import Reading

OK, YELLOW, RED = 0, 1, 2
LEVEL_NAMES = {OK: "ok", YELLOW: "yellow", RED: "red"}


@dataclass(frozen=True)
class Limit:
    red_low: float
    yellow_low: float
    yellow_high: float
    red_high: float

    def __post_init__(self) -> None:
        if not (self.red_low <= self.yellow_low <= self.yellow_high <= self.red_high):
            raise ValueError("limits must satisfy red_low <= yellow_low <= yellow_high <= red_high")


def classify(value: float, limit: Limit) -> int:
    """Return OK, YELLOW or RED. NaN counts as RED: a dead sensor is a failure."""
    if math.isnan(value) or value < limit.red_low or value > limit.red_high:
        return RED
    if value < limit.yellow_low or value > limit.yellow_high:
        return YELLOW
    return OK


@dataclass
class Violation:
    source: str
    channel: str
    level: int  # worst level seen during the violation
    start_ts: float
    end_ts: float | None  # None means still out of limits at end of data
    samples: int


def detect_violations(
    readings: Iterable[Reading],
    limits: dict[str, Limit],
    persistence: int = 3,
) -> list[Violation]:
    """Turn per-sample limit checks into violation intervals.

    A violation opens only after `persistence` consecutive out-of-limit
    samples on the same (source, channel), and closes on the first in-limit
    sample. Expects readings in time order.
    """
    if persistence < 1:
        raise ValueError("persistence must be >= 1")
    streak: dict[tuple[str, str], int] = {}
    streak_start: dict[tuple[str, str], float] = {}
    streak_worst: dict[tuple[str, str], int] = {}
    open_: dict[tuple[str, str], Violation] = {}
    out: list[Violation] = []

    for r in readings:
        for channel, value in r.channels.items():
            limit = limits.get(channel)
            if limit is None:
                continue
            key = (r.source, channel)
            level = classify(value, limit)
            if level == OK:
                if key in open_:
                    open_.pop(key).end_ts = r.ts
                streak[key] = 0
                continue
            if streak.get(key, 0) == 0:
                streak_start[key] = r.ts
                streak_worst[key] = level
            streak[key] = streak.get(key, 0) + 1
            streak_worst[key] = max(streak_worst[key], level)
            if key in open_:
                v = open_[key]
                v.level = max(v.level, level)
                v.samples = streak[key]
            elif streak[key] >= persistence:
                v = Violation(r.source, channel, streak_worst[key], streak_start[key], None, streak[key])
                open_[key] = v
                out.append(v)
    return out
