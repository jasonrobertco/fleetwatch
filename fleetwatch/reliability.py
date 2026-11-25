"""Stage 3b: silence detection and MTBF / MTTR / availability.

Design notes: docs/DESIGN.md#4-reliability
"""
from __future__ import annotations

import math
from dataclasses import dataclass
from typing import Iterable

Interval = tuple[float, float | None]


def find_stale_sources(last_seen: dict[str, float], now: float, timeout: float,
                       expected: Iterable[str] = ()) -> list[tuple[str, float]]:
    """Live view: which units have gone quiet right now?

    Returns (source, seconds silent) sorted loudest problem first. Units in
    `expected` that were never seen at all come back with silence = inf,
    because "never reported" is worse than "stopped reporting".
    """
    stale = [(s, now - t) for s, t in last_seen.items() if now - t > timeout]
    stale += [(s, math.inf) for s in expected if s not in last_seen]
    return sorted(stale, key=lambda x: (-x[1], x[0]))


def find_silences(timestamps: Iterable[float], timeout: float,
                  window_end: float | None = None) -> list[Interval]:
    """Historical view: intervals where one unit sent nothing for > timeout.

    Each interval runs from the last reading before the gap to the first
    reading after it. If the unit is still silent at window_end, the interval
    is open: (last_ts, None).
    """
    ts = sorted(timestamps)
    out: list[Interval] = [(a, b) for a, b in zip(ts, ts[1:]) if b - a > timeout]
    if ts and window_end is not None and window_end - ts[-1] > timeout:
        out.append((ts[-1], None))
    return out


def merge_intervals(intervals: Iterable[tuple[float, float]]) -> list[tuple[float, float]]:
    merged: list[tuple[float, float]] = []
    for s, e in sorted(intervals):
        if merged and s <= merged[-1][1]:
            merged[-1] = (merged[-1][0], max(merged[-1][1], e))
        else:
            merged.append((s, e))
    return merged


@dataclass(frozen=True)
class ReliabilityStats:
    window: float
    failures: int
    downtime: float
    uptime: float
    mtbf: float  # mean time between failures = uptime / failures
    mttr: float  # mean time to repair = downtime / failures
    availability: float  # uptime / window, equals MTBF / (MTBF + MTTR)


def reliability_stats(outages: Iterable[Interval], window_start: float,
                      window_end: float) -> ReliabilityStats:
    """MTBF, MTTR and availability for one unit over one window.

    Outages are clipped to the window, open outages run to window_end, and
    overlapping outages merge into one failure so a single fault reported by
    two detectors isn't double counted.
    """
    if window_end <= window_start:
        raise ValueError("window_end must be after window_start")
    clipped = []
    for s, e in outages:
        e = window_end if e is None else e
        s, e = max(s, window_start), min(e, window_end)
        if e > s:
            clipped.append((s, e))
    merged = merge_intervals(clipped)
    window = window_end - window_start
    downtime = sum(e - s for s, e in merged)
    uptime = window - downtime
    n = len(merged)
    return ReliabilityStats(
        window=window,
        failures=n,
        downtime=downtime,
        uptime=uptime,
        mtbf=uptime / n if n else math.inf,
        mttr=downtime / n if n else 0.0,
        availability=uptime / window,
    )


def fleet_mtbf(stats: Iterable[ReliabilityStats]) -> float:
    """Fleet MTBF = total operating time / total failures.

    Not the average of per-unit MTBFs: a unit with zero failures has infinite
    MTBF and would wreck the mean.
    """
    stats = list(stats)
    failures = sum(s.failures for s in stats)
    return sum(s.uptime for s in stats) / failures if failures else math.inf
