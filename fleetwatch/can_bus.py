"""Stage 9-10: CAN bus health, per node (fault confinement) and per message ID.

Design notes: docs/DESIGN.md#9-fault-confinement and docs/DESIGN.md#10-bus-monitor
"""
from __future__ import annotations

import enum
from dataclasses import dataclass

PASSIVE_LIMIT = 128  # TEC or REC at or above this -> error passive
BUS_OFF_LIMIT = 255  # TEC above this -> bus off
RECOVERY_SEQUENCES = 128  # 128 occurrences of 11 recessive bits


class NodeState(enum.Enum):
    ERROR_ACTIVE = "error_active"
    ERROR_PASSIVE = "error_passive"
    BUS_OFF = "bus_off"


@dataclass(frozen=True)
class Transition:
    step: int  # index of the event (0-based) that caused the change
    old: NodeState
    new: NodeState


class FaultConfinement:
    """ISO 11898-1 error counters for one CAN node.

    Transmit errors are punished 8x harder than receive errors (+8 vs +1)
    because a transmitter that keeps failing is more likely the broken one.
    A node that keeps failing therefore silences itself instead of
    jamming the bus for everyone else.
    """

    def __init__(self) -> None:
        self.tec = 0
        self.rec = 0
        self.transitions: list[Transition] = []
        self._state = NodeState.ERROR_ACTIVE
        self._step = -1  # incremented at the start of every event
        self._recessive_seqs = 0

    @property
    def state(self) -> NodeState:
        return self._state

    def tx_error(self) -> None:
        if self._begin():
            self.tec += 8
            self._update()

    def tx_success(self) -> None:
        if self._begin():
            self.tec = max(0, self.tec - 1)
            self._update()

    def rx_error(self) -> None:
        if self._begin():
            self.rec += 1
            self._update()

    def rx_success(self) -> None:
        if self._begin():
            # The spec lets a node with REC > 127 drop to anywhere in 119..127
            # after a good frame. Simplification chosen here: clamp to 127.
            self.rec = 127 if self.rec > 127 else max(0, self.rec - 1)
            self._update()

    def observe_recessive_sequences(self, n: int) -> None:
        """Count runs of 11 recessive bits seen on the bus. Only matters in BUS_OFF."""
        if n < 0:
            raise ValueError("n must be >= 0")
        if self._state is NodeState.BUS_OFF:
            self._recessive_seqs += n

    def recover(self) -> bool:
        """Leave BUS_OFF once 128 recessive sequences were observed.

        Returns False (and changes nothing) if not bus-off or not enough
        sequences yet. Bus-off is sticky: counters alone never bring it back.
        """
        self._step += 1
        if self._state is not NodeState.BUS_OFF or self._recessive_seqs < RECOVERY_SEQUENCES:
            return False
        self.tec = self.rec = 0
        self._recessive_seqs = 0
        self._set_state(NodeState.ERROR_ACTIVE)
        return True

    # -- internals ---------------------------------------------------------

    def _begin(self) -> bool:
        """Advance the step index; False means the event is ignored (bus-off)."""
        self._step += 1
        return self._state is not NodeState.BUS_OFF

    def _update(self) -> None:
        if self.tec > BUS_OFF_LIMIT:
            new = NodeState.BUS_OFF
        elif self.tec >= PASSIVE_LIMIT or self.rec >= PASSIVE_LIMIT:
            new = NodeState.ERROR_PASSIVE
        else:
            new = NodeState.ERROR_ACTIVE
        self._set_state(new)

    def _set_state(self, new: NodeState) -> None:
        if new is not self._state:
            self.transitions.append(Transition(self._step, self._state, new))
            self._state = new


@dataclass(frozen=True)
class IdStats:
    count: int  # frames accepted
    mean_period: float | None  # None until there are two frames (one gap)
    jitter: float | None  # population std dev of the gaps; None like mean_period
    min_gap: float | None
    max_gap: float | None


class _Gaps:
    """Welford's online mean/variance: O(1) memory instead of storing every gap."""

    def __init__(self) -> None:
        self.frames = 0
        self.last_ts: float | None = None
        self.n = 0  # gaps seen
        self.mean = 0.0
        self.m2 = 0.0  # sum of squared deviations from the running mean
        self.min_gap: float | None = None
        self.max_gap: float | None = None

    def add(self, ts: float) -> None:
        self.frames += 1
        if self.last_ts is not None:
            gap = ts - self.last_ts
            self.n += 1
            delta = gap - self.mean
            self.mean += delta / self.n
            self.m2 += delta * (gap - self.mean)  # uses the *updated* mean
            self.min_gap = gap if self.min_gap is None else min(self.min_gap, gap)
            self.max_gap = gap if self.max_gap is None else max(self.max_gap, gap)
        self.last_ts = ts


class BusMonitor:
    """Watches a CAN bus per message ID against an expected period table.

    A CAN signal is usually sent cyclically (say every 10 ms), so a message
    is "dead" when it is quiet for timeout_factor x its own period. Compare
    reliability.find_stale_sources, which uses one timeout for every unit.

    Frames whose timestamp is older than the last accepted one for that ID
    are ignored and counted in `out_of_order`: a gap computed across a
    reordering would be negative and would poison the jitter figure.
    """

    def __init__(self, expected_periods: dict[int, float], timeout_factor: float = 3.0,
                 start: float = 0.0) -> None:
        if timeout_factor <= 0 or any(p <= 0 for p in expected_periods.values()):
            raise ValueError("periods and timeout_factor must be positive")
        self.expected_periods = dict(expected_periods)
        self.timeout_factor = timeout_factor
        self.start = start  # never-seen IDs are measured from here
        self.unknown_ids: dict[int, int] = {}  # can_id -> frames seen
        self.out_of_order = 0
        self._gaps = {i: _Gaps() for i in expected_periods}

    def on_frame(self, can_id: int, ts: float) -> None:
        g = self._gaps.get(can_id)
        if g is None:
            self.unknown_ids[can_id] = self.unknown_ids.get(can_id, 0) + 1
            return
        if g.last_ts is not None and ts < g.last_ts:
            self.out_of_order += 1
            return
        g.add(ts)

    def check(self, now: float) -> list[tuple[int, float]]:
        """IDs silent for longer than factor x period, as (id, seconds silent).

        Longest silence first, ties by ID. An expected ID that never appeared
        is silent since `start`.
        """
        late = []
        for can_id, period in self.expected_periods.items():
            last = self._gaps[can_id].last_ts
            silent = now - (self.start if last is None else last)
            if silent > self.timeout_factor * period:
                late.append((can_id, silent))
        return sorted(late, key=lambda x: (-x[1], x[0]))

    def stats(self, can_id: int) -> IdStats | None:
        """Rolling stats for an expected ID, or None if the ID is not expected."""
        g = self._gaps.get(can_id)
        if g is None:
            return None
        if g.n == 0:
            return IdStats(g.frames, None, None, None, None)
        return IdStats(g.frames, g.mean, (g.m2 / g.n) ** 0.5, g.min_gap, g.max_gap)
