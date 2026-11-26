"""Summarise a SIL run from its candump log, using only the independent Python decoders.

    python scripts/sil_log_summary.py <dir>/<name>.candump.log [--json]

Everything is derived from the bus log: signals through sil/messages.dbc (fleetwatch.dbc),
UDS responses through fleetwatch.isotp and fleetwatch.diagnostics. Deadline misses come from
<name>.run.json next to the log. This is the cross-check of the C++ side, not the Phase C
analysis: it only reports what is needed to read a run at a glance.
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from fleetwatch.dbc import decode_message, load_dbc  # noqa: E402
from fleetwatch.diagnostics import parse_read_dtc_by_status_mask  # noqa: E402
from fleetwatch.isotp import IsoTpReassembler  # noqa: E402

LINE = re.compile(r"^\((\d+)\.(\d{6})\)\s+\S+\s+([0-9A-Fa-f]+)#([0-9A-Fa-f]*)$")
EPOCH = 1_700_000_000
UDS_RESPONSE = 0x7E8


def read_log(path: pathlib.Path):
    for line in path.read_text().splitlines():
        m = LINE.match(line.strip())
        if not m:
            raise ValueError(f"not a candump -L line: {line!r}")
        yield (int(m[1]) - EPOCH) + int(m[2]) / 1e6, int(m[3], 16), bytes.fromhex(m[4])


def summarise(path: pathlib.Path) -> dict:
    db = load_dbc(str(ROOT / "sil" / "messages.dbc"))
    events_table = db.value_tables[(0x7F0, "EventCode")]
    events: list[dict] = []
    telemetry: list[tuple[float, dict]] = []
    reasm = IsoTpReassembler()
    dtc_first_confirmed: dict[str, float] = {}
    dtc_first_failed: dict[str, float] = {}
    uds_responses = uds_bad = 0
    sync_est: list[tuple[float, int]] = []
    true_at_est: list[tuple[float, int]] = []
    frames = 0
    for t, cid, data in read_log(path):
        frames += 1
        if cid == 0x7F0:
            v = decode_message(db, cid, data)
            events.append({"t": t, "event": events_table.get(v["EventCode"], str(v["EventCode"])), "arg": v["EventArg"]})
            name = events[-1]["event"]
            if name == "SyncEstimate":
                sync_est.append((t, v["EventArg"]))
            elif name == "TrueClockOffsetAtEstimate":
                true_at_est.append((t, v["EventArg"]))
        elif cid == 0x100:
            telemetry.append((t, decode_message(db, cid, data)))
        elif cid == UDS_RESPONSE:
            payload = reasm.feed(data, t)
            if payload is None or payload[0] != 0x59:
                continue
            uds_responses += 1
            try:
                _, records = parse_read_dtc_by_status_mask(payload)
            except ValueError:
                uds_bad += 1
                continue
            for r in records:
                if r.status.test_failed and r.code not in dtc_first_failed:
                    dtc_first_failed[r.code] = t
                if r.status.confirmed and r.code not in dtc_first_confirmed:
                    dtc_first_confirmed[r.code] = t

    out: dict = {"log": path.name, "frames": frames, "events": events}
    if telemetry:
        sp = telemetry[-1][1]["Setpoint"]
        out["setpoint_c"] = sp
        out["time_to_within_1c_s"] = next((t for t, v in telemetry if abs(v["FluidTemp"] - sp) <= 1.0), None)
        out["final_fluid_temp_c"] = telemetry[-1][1]["FluidTemp"]
        gaps = [(b[0] - a[0], a[0]) for a, b in zip(telemetry, telemetry[1:])]
        out["telemetry_frames"] = len(telemetry)
        out["telemetry_max_gap_ms"] = round(max(g for g, _ in gaps) * 1e3, 3)
        out["telemetry_max_gap_at_s"] = round(max(gaps)[1], 3)
        out["max_fluid_temp_c"] = max(v["FluidTemp"] for _, v in telemetry)
    out["dtc_first_confirmed_s"] = dtc_first_confirmed
    out["dtc_first_failed_s"] = dtc_first_failed
    out["uds_positive_responses"] = uds_responses
    out["uds_malformed"] = uds_bad
    out["isotp_errors"] = {e: reasm.errors.count(e) for e in set(reasm.errors)}
    starts = {e["event"]: e["t"] for e in events}
    out["injection_to_confirmed_s"] = {}
    for inj, code in (("SensorStuckStart", "P0116"),):
        if inj in starts and code in dtc_first_confirmed:
            out["injection_to_confirmed_s"][code] = round(dtc_first_confirmed[code] - starts[inj], 4)
    if sync_est and len(sync_est) == len(true_at_est):
        errs = [est - true for (_, est), (_, true) in zip(sync_est, true_at_est)]
        out["sync_estimates"] = len(errs)
        out["sync_estimate_error_ns"] = {"min": min(errs), "max": max(errs), "mean": round(sum(errs) / len(errs), 1)}
    true_offsets = [(e["t"], e["arg"]) for e in events if e["event"] == "TrueClockOffset"]
    if true_offsets:
        out["true_offset_first_ns"] = true_offsets[0][1]
        out["true_offset_final_ns"] = true_offsets[-1][1]
        settled = [abs(a) for _, a in true_offsets[3:]]  # skip the first exchanges while it converges
        if settled:
            out["true_offset_abs_max_after_convergence_ns"] = max(settled)
            out["true_offset_abs_mean_after_convergence_ns"] = round(sum(settled) / len(settled), 1)
    run_json = path.with_name(path.name.replace(".candump.log", ".run.json"))
    if run_json.exists():
        tasks = json.loads(run_json.read_text())["scheduler"]["tasks"]
        out["deadline_misses"] = {t["name"]: t["deadline_misses"] for t in tasks}
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("log", type=pathlib.Path)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--strict", action="store_true",
                    help="exit 1 unless every UDS response reassembled and parsed cleanly")
    args = ap.parse_args()
    s = summarise(args.log)
    if args.json:
        print(json.dumps(s, indent=1))
    else:
        for k, v in s.items():
            if k != "events":
                print(f"{k}: {v}")
        print("events:", [(round(e["t"], 4), e["event"], e["arg"]) for e in s["events"] if e["event"] not in ("TrueClockOffset", "SyncEstimate", "TrueClockOffsetAtEstimate")])
    if args.strict and (not s["uds_positive_responses"] or s["uds_malformed"] or s["isotp_errors"]):
        print("strict: UDS responses missing or malformed", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
