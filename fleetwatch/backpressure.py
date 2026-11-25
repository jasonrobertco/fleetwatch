"""What happens when data arrives faster than you can process it?

A deterministic tick simulation, so the tradeoff between policies shows up as
numbers instead of flaky thread timing.
Design notes: docs/DESIGN.md#7-backpressure
"""
from __future__ import annotations

from collections import deque
from dataclasses import dataclass
from typing import Sequence

POLICIES = ("block", "drop_newest", "drop_oldest")


@dataclass(frozen=True)
class BackpressureStats:
    policy: str
    offered: int
    processed: int
    dropped: int
    max_queue_depth: int
    max_upstream_backlog: int  # only grows under "block": the producer is holding it
    max_latency_ticks: int
    ticks: int


def simulate_backpressure(arrivals: Sequence[int], service_rate: int, maxsize: int,
                          policy: str = "block") -> BackpressureStats:
    """Each tick: arrivals[tick] items show up, the queue admits what it can
    under `policy`, then the consumer processes up to service_rate items.
    Runs until all arrivals are processed or dropped.

    block:       queue full -> producer waits. No loss, latency and upstream memory grow.
    drop_newest: queue full -> reject the new item. Keeps old data, loses fresh data.
    drop_oldest: queue full -> evict the oldest. Keeps fresh data, loses history.
    """
    if policy not in POLICIES:
        raise ValueError(f"policy must be one of {POLICIES}")
    if service_rate < 1 or maxsize < 1:
        raise ValueError("service_rate and maxsize must be >= 1")

    queue: deque[int] = deque()  # each item is its arrival tick
    upstream: deque[int] = deque()
    offered = processed = dropped = 0
    max_q = max_up = max_lat = 0
    tick = 0
    while tick < len(arrivals) or queue or upstream:
        if tick < len(arrivals):
            upstream.extend([tick] * arrivals[tick])
            offered += arrivals[tick]

        if policy == "block":
            while upstream and len(queue) < maxsize:
                queue.append(upstream.popleft())
        else:
            while upstream:
                item = upstream.popleft()
                if len(queue) < maxsize:
                    queue.append(item)
                elif policy == "drop_newest":
                    dropped += 1
                else:
                    queue.popleft()
                    dropped += 1
                    queue.append(item)

        max_q = max(max_q, len(queue))
        max_up = max(max_up, len(upstream))
        for _ in range(min(service_rate, len(queue))):
            max_lat = max(max_lat, tick - queue.popleft())
            processed += 1
        tick += 1

    return BackpressureStats(policy, offered, processed, dropped, max_q, max_up, max_lat, tick)
