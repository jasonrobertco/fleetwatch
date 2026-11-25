"""python -m fleetwatch --units 20 --minutes 30 --seed 7 --db fleet.db"""
from __future__ import annotations

import argparse

from .pipeline import format_report, run_pipeline
from .sim import simulate_fleet
from .store import connect


def main() -> None:
    p = argparse.ArgumentParser(description="Simulate a fleet and run the health pipeline on it.")
    p.add_argument("--units", type=int, default=10)
    p.add_argument("--minutes", type=float, default=10)
    p.add_argument("--seed", type=int, default=0)
    p.add_argument("--db", default=":memory:", help="SQLite path. Run twice with a file to see idempotency.")
    args = p.parse_args()

    stream = simulate_fleet(units=args.units, duration_s=args.minutes * 60, seed=args.seed)
    conn = connect(args.db)
    run_id = f"sim-u{args.units}-m{args.minutes:g}-s{args.seed}"
    print(format_report(run_pipeline(stream, conn, run_id)))


if __name__ == "__main__":
    main()
