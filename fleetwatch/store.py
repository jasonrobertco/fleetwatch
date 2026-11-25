"""Stage 5: idempotent load into SQLite. Running the same upload twice is safe,
and a load that crashed halfway resumes instead of duplicating.

Design notes: docs/DESIGN.md#6-store
"""
from __future__ import annotations

import hashlib
import json
import sqlite3
from dataclasses import dataclass
from typing import Sequence

from .models import Reading

SCHEMA = """
CREATE TABLE IF NOT EXISTS runs (
    run_id      TEXT PRIMARY KEY,
    fingerprint TEXT NOT NULL,
    status      TEXT NOT NULL CHECK (status IN ('loading', 'complete')),
    row_count   INTEGER
);
CREATE TABLE IF NOT EXISTS readings (
    run_id  TEXT NOT NULL REFERENCES runs(run_id),
    source  TEXT NOT NULL,
    channel TEXT NOT NULL,
    ts      REAL NOT NULL,
    value   REAL,
    PRIMARY KEY (run_id, source, channel, ts)
);
"""


class RunConflictError(Exception):
    """Same run_id, different data. Refuse rather than silently mix two runs."""


@dataclass(frozen=True)
class IngestResult:
    run_id: str
    inserted: int
    skipped: int
    already_complete: bool


def connect(path: str = ":memory:") -> sqlite3.Connection:
    conn = sqlite3.connect(path)
    conn.executescript(SCHEMA)
    return conn


def fingerprint(readings: Sequence[Reading]) -> str:
    """Content hash that ignores arrival order."""
    canon = sorted((r.source, r.seq, r.ts, sorted(r.channels.items())) for r in readings)
    return hashlib.sha256(json.dumps(canon).encode()).hexdigest()


def ingest_run(conn: sqlite3.Connection, run_id: str, readings: Sequence[Reading],
               batch_size: int = 5000) -> IngestResult:
    """Load one run. Safe to call again with the same run_id and data.

    - Same run_id, same data, already complete: no-op.
    - Same run_id, same data, status 'loading' (earlier crash): resume.
      INSERT OR IGNORE on the primary key skips rows that already landed.
    - Same run_id, different data: RunConflictError.

    Commits per batch so a huge file doesn't hold one giant transaction.
    """
    fp = fingerprint(readings)
    row = conn.execute("SELECT fingerprint, status FROM runs WHERE run_id = ?", (run_id,)).fetchone()
    if row is not None:
        if row[0] != fp:
            raise RunConflictError(f"run {run_id!r} already exists with different data")
        if row[1] == "complete":
            total = sum(len(r.channels) for r in readings)
            return IngestResult(run_id, 0, total, True)

    rows = [(run_id, r.source, ch, r.ts, v) for r in readings for ch, v in sorted(r.channels.items())]
    with conn:
        conn.execute(
            "INSERT OR IGNORE INTO runs (run_id, fingerprint, status) VALUES (?, ?, 'loading')",
            (run_id, fp),
        )
    inserted = 0
    for i in range(0, len(rows), batch_size):
        with conn:
            before = conn.total_changes
            conn.executemany("INSERT OR IGNORE INTO readings VALUES (?, ?, ?, ?, ?)",
                             rows[i : i + batch_size])
            inserted += conn.total_changes - before
    with conn:
        conn.execute("UPDATE runs SET status = 'complete', row_count = ? WHERE run_id = ?",
                     (len(rows), run_id))
    return IngestResult(run_id, inserted, len(rows) - inserted, False)
