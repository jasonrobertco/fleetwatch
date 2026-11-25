"""Fake fleet. Produces a CCSDS byte stream with the problems real links have:
loss, duplicates, out-of-order delivery, a unit going silent, and a unit
running hot. Seeded, so every run with the same arguments is identical.
"""
from __future__ import annotations

import random
import struct

from .decode import encode_ccsds_packet
from .ordering import SEQ_MODULO

PAYLOAD = struct.Struct(">dff")  # ts (float64), temp_c (float32), current_a (float32)
BASE_APID = 100


def source_name(apid: int) -> str:
    return f"unit-{apid:03d}"


def simulate_fleet(
    units: int = 10,
    duration_s: float = 600.0,
    period_s: float = 1.0,
    seed: int = 0,
    loss: float = 0.01,
    duplicate: float = 0.005,
    late: float = 0.01,
    silent_units: int = 1,
    hot_units: int = 1,
) -> bytes:
    rng = random.Random(seed)
    timed: list[tuple[float, bytes]] = []
    for u in range(units):
        apid = BASE_APID + u
        silent = None
        if u < silent_units:
            start = rng.uniform(0.2, 0.6) * duration_s
            silent = (start, start + 60.0)
        hot = None
        if silent_units <= u < silent_units + hot_units:
            start = rng.uniform(0.2, 0.6) * duration_s
            hot = (start, start + 90.0)

        seq = 0
        t = 0.0
        while t < duration_s:
            if silent and silent[0] <= t < silent[1]:
                t += period_s  # unit is off: sends nothing, counter doesn't move
                continue
            temp = 20.0 + rng.gauss(0, 0.5)
            if hot and hot[0] <= t < hot[1]:
                frac = (t - hot[0]) / (hot[1] - hot[0])
                temp += 27.0 if 1 / 3 <= frac < 2 / 3 else 20.0  # yellow, red, yellow
            current = 1.5 + rng.gauss(0, 0.05)
            pkt = encode_ccsds_packet(apid, seq, PAYLOAD.pack(t, temp, current))
            seq = (seq + 1) % SEQ_MODULO
            if rng.random() >= loss:
                arrival = t + rng.uniform(0, 0.2)
                if rng.random() < late:
                    arrival += rng.uniform(1.0, 3.0)
                timed.append((arrival, pkt))
                if rng.random() < duplicate:
                    timed.append((arrival + rng.uniform(0, 0.5), pkt))
            t += period_s
    timed.sort(key=lambda x: x[0])
    return b"".join(p for _, p in timed)
