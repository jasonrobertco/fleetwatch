"""Copy the package to practice/ with exercise function bodies blanked out.

    python scripts/make_practice.py                 # blank every exercise
    python scripts/make_practice.py reorder dedupe  # blank only these
    python scripts/make_practice.py IsoTpReassembler.feed  # one method (a bare name matches any class)
    PRACTICE=1 pytest tests/test_ordering.py        # test your version

Signatures and docstrings stay, comments and bodies go. practice/ is gitignored.
"""
from __future__ import annotations

import ast
import pathlib
import shutil
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = ROOT / "fleetwatch"
DST = ROOT / "practice" / "fleetwatch"

EXERCISES = {
    "decode.py": ["decode_ccsds_packet", "split_packets", "decode_can_signal",
                  "can_fd_dlc_to_len", "len_to_can_fd_dlc"],
    "crc.py": ["crc8_sae_j1850", "crc16_ccitt", "verify_crc8"],
    "can_bus.py": ["FaultConfinement.tx_error", "FaultConfinement.rx_success",
                   "FaultConfinement.recover", "FaultConfinement._update",
                   "BusMonitor.on_frame", "BusMonitor.check", "BusMonitor.stats", "_Gaps.add"],
    "diagnostics.py": ["decode_dtc_status", "format_dtc", "parse_read_dtc_by_status_mask"],
    "isotp.py": ["IsoTpReassembler.feed", "build_flow_control", "segment"],
    "uds.py": ["parse_uds_response", "compute_key", "SecurityAccessServer.request_seed",
               "SecurityAccessServer.send_key"],
    "secoc.py": ["SecOcSender.protect", "SecOcReceiver.verify", "SecOcReceiver.resync"],
    "firmware.py": ["sign_manifest", "verify_update"],
    "ordering.py": ["dedupe", "reorder", "find_sequence_gaps"],
    "limits.py": ["classify", "detect_violations"],
    "reliability.py": ["find_stale_sources", "find_silences", "merge_intervals",
                       "reliability_stats", "fleet_mtbf"],
    "aggregate.py": ["summarize_events"],
    "store.py": ["ingest_run"],
    "backpressure.py": ["simulate_backpressure"],
}


class Blank(ast.NodeTransformer):
    def __init__(self, names: set[str]):
        self.names = names
        self.cls: str | None = None

    def visit_ClassDef(self, node: ast.ClassDef) -> ast.ClassDef:
        outer, self.cls = self.cls, node.name
        self.generic_visit(node)
        self.cls = outer
        return node

    def visit_FunctionDef(self, node: ast.FunctionDef) -> ast.FunctionDef:
        qualified = f"{self.cls}.{node.name}" if self.cls else node.name
        if qualified not in self.names:
            return node
        body: list[ast.stmt] = []
        if ast.get_docstring(node) is not None:
            body.append(node.body[0])
        body.append(ast.parse(f'raise NotImplementedError("your turn: {node.name}")').body[0])
        node.body = body
        return node


def main(only: list[str]) -> None:
    if DST.exists():
        shutil.rmtree(DST)
    shutil.copytree(SRC, DST, ignore=shutil.ignore_patterns("__pycache__"))
    for fname, funcs in EXERCISES.items():
        targets = {f for f in funcs if not only or f in only or f.split(".")[-1] in only}
        if not targets:
            continue
        path = DST / fname
        tree = Blank(targets).visit(ast.parse(path.read_text()))
        path.write_text(ast.unparse(ast.fix_missing_locations(tree)) + "\n")
        print(f"{fname}: blanked {', '.join(sorted(targets))}")
    print(f"\nwrote {DST.relative_to(ROOT)}. Run: PRACTICE=1 pytest")


if __name__ == "__main__":
    main(sys.argv[1:])
