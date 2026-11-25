"""Stage 2: make the stream trustworthy. Remove duplicates, restore time order,
find lost packets.

Design notes: docs/DESIGN.md#2-ordering
"""
from __future__ import annotations

import heapq
import itertools
import math
from dataclasses import dataclass
from typing import Iterable

from .models import Reading

SEQ_MODULO = 1 << 14  # CCSDS sequence count is 14 bits


def dedupe(readings: Iterable[Reading]) -> tuple[list[Reading], int]:
    """Drop exact repeats of (source, seq, ts). Keeps the first copy.

    Returns (unique readings in arrival order, number of duplicates dropped).
    seq alone is not a safe key because it wraps; seq + ts is.
    """
    seen: set[tuple[str, int, float]] = set()
    out: list[Reading] = []
    dropped = 0
    for r in readings:
        key = (r.source, r.seq, r.ts)
        if key in seen:
            dropped += 1
            continue
        seen.add(key)
        out.append(r)
    return out, dropped


def reorder(readings: Iterable[Reading], max_lateness: float) -> tuple[list[Reading], int]:
    """Re-sort by event time, tolerating readings up to max_lateness seconds late.

    Holds readings in a min-heap and releases everything older than the
    watermark (newest ts seen - max_lateness). Anything that shows up older
    than what was already released is too late and gets counted, not inserted.

    Returns (time-ordered readings, number dropped as too late).
    """
    heap: list[tuple[float, int, Reading]] = []
    tiebreak = itertools.count()  # Readings aren't comparable; keep heap stable
    out: list[Reading] = []
    late = 0
    newest = -math.inf
    released_up_to = -math.inf
    for r in readings:
        if r.ts < released_up_to:
            late += 1
            continue
        heapq.heappush(heap, (r.ts, next(tiebreak), r))
        newest = max(newest, r.ts)
        watermark = newest - max_lateness
        while heap and heap[0][0] <= watermark:
            ts, _, item = heapq.heappop(heap)
            out.append(item)
            released_up_to = ts
    while heap:
        out.append(heapq.heappop(heap)[2])
    return out, late


@dataclass(frozen=True)
class SeqGap:
    source: str
    ts: float  # time of the first reading after the gap
    after_seq: int
    missing: int


def find_sequence_gaps(readings: Iterable[Reading], modulo: int = SEQ_MODULO) -> list[SeqGap]:
    """Find runs of lost packets per source from sequence counters.

    Handles wraparound: 16383 -> 0 is a step of 1, not a jump back. A step of
    0 is a duplicate. A step larger than half the counter space is treated as
    a late, out-of-order packet, not a giant gap.
    """
    last: dict[str, int] = {}
    gaps: list[SeqGap] = []
    for r in readings:
        prev = last.get(r.source)
        if prev is None:
            last[r.source] = r.seq
            continue
        step = (r.seq - prev) % modulo
        if step == 0 or step > modulo // 2:
            continue
        if step > 1:
            gaps.append(SeqGap(r.source, r.ts, prev, step - 1))
        last[r.source] = r.seq
    return gaps
