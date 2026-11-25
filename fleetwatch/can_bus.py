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
