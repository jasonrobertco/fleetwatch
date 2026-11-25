"""Stage 4: collapse thousands of events into a ranked summary a human can read.

Design notes: docs/DESIGN.md#5-aggregate
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Collection, Iterable, Sequence

from .models import Event


@dataclass(frozen=True)
class EventSummary:
    key: tuple
    count: int
    units: int  # distinct sources affected
    first_ts: float
    last_ts: float
    worst_severity: int


def summarize_events(
    events: Iterable[Event],
    *,
    by: Sequence[str] = ("source", "code"),
    codes: Collection[str] | None = None,
    min_severity: int = 0,
    top: int | None = None,
) -> list[EventSummary]:
    """Filter, group, count, rank. SQL equivalent:

        SELECT <by>, COUNT(*), COUNT(DISTINCT source), MIN(ts), MAX(ts), MAX(severity)
        FROM events WHERE code IN <codes> AND severity >= <min_severity>
        GROUP BY <by> ORDER BY MAX(severity) DESC, COUNT(*) DESC LIMIT <top>

    One pass, O(n) time, memory O(number of groups), so it streams.
    """
    groups: dict[tuple, list] = {}
    for e in events:
        if codes is not None and e.code not in codes:
            continue
        if e.severity < min_severity:
            continue
        key = tuple(getattr(e, f) for f in by)
        g = groups.get(key)
        if g is None:
            groups[key] = [1, {e.source}, e.ts, e.ts, e.severity]
        else:
            g[0] += 1
            g[1].add(e.source)
            g[2] = min(g[2], e.ts)
            g[3] = max(g[3], e.ts)
            g[4] = max(g[4], e.severity)
    rows = [EventSummary(k, c, len(u), f, l, s) for k, (c, u, f, l, s) in groups.items()]
    rows.sort(key=lambda r: (-r.worst_severity, -r.count, r.key))
    return rows[:top] if top is not None else rows
