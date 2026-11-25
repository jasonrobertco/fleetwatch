"""Wires the stages together: bytes -> readings -> clean stream -> events -> summary + DB."""
from __future__ import annotations

import sqlite3
from collections import defaultdict
from dataclasses import dataclass

from .aggregate import EventSummary, summarize_events
from .decode import IDLE_APID, split_packets
from .limits import LEVEL_NAMES, Limit, Violation, detect_violations
from .models import Event, Reading
from .ordering import SeqGap, dedupe, find_sequence_gaps, reorder
from .reliability import ReliabilityStats, find_silences, fleet_mtbf, reliability_stats
from .sim import PAYLOAD, source_name
from .store import IngestResult, ingest_run

DEFAULT_LIMITS = {
    "temp_c": Limit(red_low=-10, yellow_low=0, yellow_high=35, red_high=45),
    "current_a": Limit(red_low=0.0, yellow_low=0.5, yellow_high=2.5, red_high=3.0),
}


@dataclass
class Report:
    packets: int
    trailing_bytes: int
    duplicates: int
    late_dropped: int
    gaps: list[SeqGap]
    violations: list[Violation]
    silences: dict[str, list]
    reliability: dict[str, ReliabilityStats]
    fleet_mtbf: float
    by_unit: list[EventSummary]
    by_code: list[EventSummary]
    ingest: IngestResult


def to_reading(apid: int, seq: int, payload: bytes) -> Reading:
    ts, temp, current = PAYLOAD.unpack(payload)
    return Reading(source_name(apid), seq, ts, {"temp_c": temp, "current_a": current})


def run_pipeline(
    stream: bytes,
    conn: sqlite3.Connection,
    run_id: str,
    *,
    limits: dict[str, Limit] = DEFAULT_LIMITS,
    max_lateness: float = 5.0,
    silence_timeout: float = 5.0,
    persistence: int = 3,
) -> Report:
    packets, rest = split_packets(stream)
    readings = [to_reading(p.apid, p.sequence_count, p.payload) for p in packets if p.apid != IDLE_APID]

    readings, dups = dedupe(readings)
    readings, late = reorder(readings, max_lateness)
    gaps = find_sequence_gaps(readings)
    violations = detect_violations(readings, limits, persistence)

    ts_by_source: dict[str, list[float]] = defaultdict(list)
    for r in readings:
        ts_by_source[r.source].append(r.ts)
    start = min(r.ts for r in readings)
    end = max(r.ts for r in readings)
    silences = {s: find_silences(ts, silence_timeout, end) for s, ts in ts_by_source.items()}
    rel = {s: reliability_stats(iv, start, end) for s, iv in silences.items()}

    events = [Event(g.source, g.ts, "packet_loss", 1) for g in gaps]
    events += [Event(v.source, v.start_ts, f"{v.channel}_{LEVEL_NAMES[v.level]}", v.level) for v in violations]
    events += [Event(s, a, "silent", 2) for s, iv in silences.items() for a, _ in iv]

    return Report(
        packets=len(packets),
        trailing_bytes=len(rest),
        duplicates=dups,
        late_dropped=late,
        gaps=gaps,
        violations=violations,
        silences=silences,
        reliability=rel,
        fleet_mtbf=fleet_mtbf(rel.values()),
        by_unit=summarize_events(events),
        by_code=summarize_events(events, by=("code",)),
        ingest=ingest_run(conn, run_id, readings),
    )


def format_report(rep: Report) -> str:
    lines = [
        f"packets {rep.packets}  duplicates dropped {rep.duplicates}  too late {rep.late_dropped}"
        f"  lost (seq gaps) {sum(g.missing for g in rep.gaps)}",
        "",
        "events by code",
    ]
    for s in rep.by_code:
        lines.append(f"  {s.key[0]:<14} count {s.count:>4}  units {s.units:>3}  worst sev {s.worst_severity}")
    lines += ["", "top units"]
    for s in rep.by_unit[:5]:
        src, code = s.key
        lines.append(f"  {src}  {code:<14} count {s.count:>4}  first {s.first_ts:7.1f}s  last {s.last_ts:7.1f}s")
    lines += ["", "units below 100% availability"]
    for src, st in sorted(rep.reliability.items(), key=lambda kv: kv[1].availability):
        if st.failures:
            lines.append(f"  {src}  avail {st.availability:.2%}  failures {st.failures}"
                         f"  MTTR {st.mttr:.0f}s  MTBF {st.mtbf:.0f}s")
    lines += [
        "",
        f"fleet MTBF {rep.fleet_mtbf:.0f}s",
        f"db: inserted {rep.ingest.inserted}, skipped {rep.ingest.skipped}"
        + ("  (run already loaded, no-op)" if rep.ingest.already_complete else ""),
    ]
    return "\n".join(lines)
