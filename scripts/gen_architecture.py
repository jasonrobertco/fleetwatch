"""Generate the data that docs/architecture.html embeds.

    python scripts/gen_architecture.py          # rewrite the embedded JSON
    python scripts/gen_architecture.py --check  # exit 1 if it is out of date

Everything in the JSON comes from the code:

- modules, imports, public functions/classes, signatures, docstring first
  lines and line numbers: parsed with `ast`, nothing is imported for this part
- DESIGN.md sections: from each module's "Design notes: docs/DESIGN.md#..." line
- test files: whichever tests/*.py import the module
- data-flow edges: variables traced through the wiring functions
  (run_pipeline, main) from the call that produced them to the call that uses them
- fleet_run: counts from one seeded simulate_fleet + run_pipeline run (L1)
- isotp / secoc / fault_trace: the real isotp.segment, secoc and
  can_bus.FaultConfinement driven with fixed inputs (L4 sequence diagrams)
- system_model: docs/system_model.json, embedded verbatim (hand-written boxes,
  edges, fault paths and the module -> level map)
- the packet walkthrough sample: produced by running the real stage functions
  on a small fixed stream
- branch_only: modules missing from the `main` branch (git ls-tree). This is
  the one field that depends on git state, so the staleness test ignores it.

Hand-written text (layer labels, walkthrough narration, CAN field notes) lives
in the HTML itself and refers to code as fn:module.name. tests/test_architecture.py
checks every such reference still exists.
"""
from __future__ import annotations

import argparse
import ast
import dataclasses
import inspect
import json
import pathlib
import re
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
PKG = ROOT / "fleetwatch"
HTML = ROOT / "docs" / "architecture.html"
DESIGN = ROOT / "docs" / "DESIGN.md"
TESTS = ROOT / "tests"
MODEL = ROOT / "docs" / "system_model.json"
BEGIN = "<!-- BEGIN GENERATED: arch-data -->"
END = "<!-- END GENERATED: arch-data -->"


# ---------------------------------------------------------------- ast parsing

def _first_line(doc: str | None) -> str:
    return doc.strip().splitlines()[0].strip() if doc else ""


def _signature(fn: ast.FunctionDef) -> str:
    args = ast.unparse(fn.args)
    ret = f" -> {ast.unparse(fn.returns)}" if fn.returns else ""
    return f"({args}){ret}"


def _is_public(name: str) -> bool:
    return not name.startswith("_") or name == "__init__"


def _class_info(node: ast.ClassDef) -> dict:
    fields = []
    methods = []
    for item in node.body:
        if isinstance(item, ast.AnnAssign) and isinstance(item.target, ast.Name):
            fields.append({"name": item.target.id, "type": ast.unparse(item.annotation)})
        elif isinstance(item, ast.FunctionDef) and _is_public(item.name):
            is_prop = any(ast.unparse(d) == "property" for d in item.decorator_list)
            methods.append({
                "name": item.name,
                "signature": _signature(item),
                "doc": _first_line(ast.get_docstring(item)),
                "line": item.lineno,
                "property": is_prop,
            })
    return {
        "name": node.name,
        "kind": "class",
        "bases": [ast.unparse(b) for b in node.bases],
        "decorators": [ast.unparse(d) for d in node.decorator_list],
        "doc": _first_line(ast.get_docstring(node)),
        "line": node.lineno,
        "fields": fields,
        "methods": methods,
    }


def _design_sections() -> dict[str, str]:
    """GitHub-style anchor -> heading text for every ## heading in DESIGN.md."""
    out = {}
    for line in DESIGN.read_text().splitlines():
        if line.startswith("## "):
            title = line[3:].strip()
            anchor = re.sub(r"[^\w\- ]", "", title.lower()).replace(" ", "-")
            out[anchor] = title
    return out


def _tests_importing(mod: str) -> list[str]:
    pat = re.compile(rf"\bfleetwatch\.{mod}\b|from fleetwatch import [^\n]*\b{mod}\b")
    return sorted(p.name for p in TESTS.glob("test_*.py") if pat.search(p.read_text()))


def parse_modules() -> dict[str, dict]:
    sections = _design_sections()
    modules: dict[str, dict] = {}
    for path in sorted(PKG.glob("*.py")):
        name = path.stem
        if name == "__init__":
            continue
        tree = ast.parse(path.read_text())
        doc = ast.get_docstring(tree) or ""
        imports: dict[str, list[str]] = {}
        stdlib: set[str] = set()
        symbols = []
        constants = []
        for node in tree.body:
            if isinstance(node, ast.ImportFrom):
                if node.level == 1 and node.module:
                    imports.setdefault(node.module, []).extend(a.name for a in node.names)
                elif node.level == 0 and node.module and node.module != "__future__":
                    stdlib.add(node.module.split(".")[0])
            elif isinstance(node, ast.Import):
                stdlib.update(a.name.split(".")[0] for a in node.names)
            elif isinstance(node, ast.FunctionDef) and _is_public(node.name):
                symbols.append({
                    "name": node.name,
                    "kind": "function",
                    "signature": _signature(node),
                    "doc": _first_line(ast.get_docstring(node)),
                    "line": node.lineno,
                })
            elif isinstance(node, ast.ClassDef) and _is_public(node.name):
                symbols.append(_class_info(node))
            elif isinstance(node, ast.Assign) and len(node.targets) == 1:
                t = node.targets[0]
                if isinstance(t, ast.Name) and t.id.isupper():
                    constants.append({"name": t.id, "value": ast.unparse(node.value), "line": node.lineno})
        design = []
        for anchor in re.findall(r"docs/DESIGN\.md#([\w\-]+)", doc):
            design.append({"anchor": anchor, "title": sections.get(anchor)})
        modules[name] = {
            "file": f"fleetwatch/{path.name}",
            "doc": _first_line(doc),
            "imports": {k: sorted(set(v)) for k, v in sorted(imports.items())},
            "stdlib": sorted(stdlib),
            "symbols": symbols,
            "constants": constants,
            "design": design,
            "tests": _tests_importing(name),
            "lines": len(path.read_text().splitlines()),
        }
    return modules


# ----------------------------------------------------------- data-flow tracing

def _names(node: ast.AST) -> set[str]:
    return {n.id for n in ast.walk(node) if isinstance(n, ast.Name) and isinstance(n.ctx, ast.Load)}


def _target_names(t: ast.AST) -> list[str]:
    if isinstance(t, ast.Name):
        return [t.id]
    if isinstance(t, (ast.Tuple, ast.List)):
        return [n for e in t.elts for n in _target_names(e)]
    return []


def _root_name(node: ast.AST) -> str | None:
    while isinstance(node, (ast.Attribute, ast.Subscript, ast.Call)):
        node = node.func if isinstance(node, ast.Call) else node.value
    return node.id if isinstance(node, ast.Name) else None


def trace_flow(modules: dict[str, dict]) -> list[dict]:
    """Edges module A -> module B labelled with the variables passed.

    Inside each function that calls into other package modules, follow every
    variable from the stage-function call that produced it to the
    stage-function call that consumes it. Classes (Reading, Event, Report) and
    builtins pass data through without becoming a node of their own.
    """
    funcs_by_mod = {m: {s["name"] for s in d["symbols"] if s["kind"] == "function"}
                    for m, d in modules.items()}
    edges: dict[tuple[str, str], set[str]] = {}

    for mod in modules:
        tree = ast.parse((PKG / f"{mod}.py").read_text())
        imported = {}  # local name -> module it comes from, functions only
        for m, names in modules[mod]["imports"].items():
            for n in names:
                if n in funcs_by_mod.get(m, ()):
                    imported[n] = m
        for fn in tree.body:
            if not isinstance(fn, ast.FunctionDef):
                continue
            prod: dict[str, set[str]] = {}

            def value(node: ast.AST) -> set[str]:
                if isinstance(node, ast.Call) and not (
                    isinstance(node.func, ast.Name) and node.func.id in imported
                ):
                    # Not a stage call (a class, builtin or method): look inside.
                    out: set[str] = set()
                    for a in [*node.args, *(k.value for k in node.keywords)]:
                        out |= value(a)
                    if isinstance(node.func, ast.Attribute):
                        out |= value(node.func.value)
                    return out
                called = {imported[c.func.id] for c in ast.walk(node)
                          if isinstance(c, ast.Call) and isinstance(c.func, ast.Name)
                          and c.func.id in imported}
                srcs = [(m, v) for v in _names(node) for m in prod.get(v, ())]
                if not called:
                    return {m for m, _ in srcs}
                for dst in called:
                    for m, v in srcs:
                        if m != dst:
                            edges.setdefault((m, dst), set()).add(v)
                return called

            def block(stmts: list[ast.stmt]) -> None:
                for st in stmts:
                    if isinstance(st, ast.Assign):
                        out = value(st.value)
                        for t in st.targets:
                            for n in _target_names(t):
                                prod[n] = set(out)
                    elif isinstance(st, ast.AnnAssign) and st.value is not None:
                        for n in _target_names(st.target):
                            prod[n] = value(st.value)
                    elif isinstance(st, ast.AugAssign):
                        for n in _target_names(st.target):
                            prod[n] = prod.get(n, set()) | value(st.value)
                    elif isinstance(st, ast.For):
                        out = value(st.iter)
                        for n in _target_names(st.target):
                            prod[n] = set(out)
                        block(st.body)
                    elif isinstance(st, ast.Expr):
                        out = value(st.value)
                        # x[k].append(v) and friends: x now carries what v carried.
                        root = _root_name(st.value.func) if isinstance(st.value, ast.Call) else None
                        if root and out:
                            prod[root] = prod.get(root, set()) | out
                    elif isinstance(st, ast.Return) and st.value is not None:
                        value(st.value)
                    elif isinstance(st, (ast.If, ast.With)):
                        block(st.body)
                        block(getattr(st, "orelse", []))

            block(fn.body)

    return [{"from": a, "to": b, "vars": sorted(v)} for (a, b), v in sorted(edges.items())]


# ---------------------------------------------------- walkthrough sample (runs code)

def _plain(x):
    """JSON-safe form that still prints like Python on the page.

    Floats become "f:<repr>" so 412.0 doesn't turn into 412 in JavaScript,
    and tuples are tagged so they print with parentheses.
    """
    if dataclasses.is_dataclass(x) and not isinstance(x, type):
        return {"_type": type(x).__name__, **{f.name: _plain(getattr(x, f.name)) for f in dataclasses.fields(x)}}
    if isinstance(x, (bytes, bytearray)):
        return {"_type": "bytes", "hex": bytes(x).hex(" ")}
    if isinstance(x, dict):
        return {str(k): _plain(v) for k, v in x.items()}
    if isinstance(x, tuple):
        return {"_type": "tuple", "items": [_plain(v) for v in x]}
    if isinstance(x, list):
        return [_plain(v) for v in x]
    if isinstance(x, float):
        return f"f:{x!r}"
    return x


def build_sample() -> dict:
    """Run the real stages on a tiny stream and record every intermediate.

    unit-101 runs hot and has one duplicate, one late and one lost packet.
    unit-100 goes quiet for 11 s without its sequence counter moving.
    Featured packet: unit-101, seq 412.
    """
    if str(ROOT) not in sys.path:
        sys.path.insert(0, str(ROOT))
    from fleetwatch import pipeline
    from fleetwatch.aggregate import summarize_events
    from fleetwatch.decode import IDLE_APID, decode_ccsds_packet, encode_ccsds_packet, split_packets
    from fleetwatch.limits import LEVEL_NAMES, classify, detect_violations
    from fleetwatch.models import Event
    from fleetwatch.ordering import dedupe, find_sequence_gaps, reorder
    from fleetwatch.reliability import find_silences, reliability_stats
    from fleetwatch.sim import PAYLOAD
    from fleetwatch.store import connect, ingest_run

    defaults = {k: p.default for k, p in inspect.signature(pipeline.run_pipeline).parameters.items()
                if p.default is not inspect.Parameter.empty}

    # (apid, seq, ts, temp_c) in arrival order
    arrivals = [
        (100, 0, 405.0, 21.0),
        (101, 410, 410.0, 41.0),
        (101, 411, 411.0, 46.2),
        (101, 412, 412.0, 47.1),
        (101, 412, 412.0, 47.1),   # duplicate delivery
        (101, 414, 414.0, 45.9),
        (101, 413, 413.0, 46.8),   # arrives after 414: late
        # (101, 415, ...) lost on the link
        (101, 416, 416.0, 38.0),
        (100, 1, 416.0, 21.2),     # unit-100 back after 11 s; seq only moved by 1
        (101, 417, 417.0, 25.0),
    ]
    packets_raw = [encode_ccsds_packet(a, s, PAYLOAD.pack(t, temp, 1.5)) for a, s, t, temp in arrivals]
    featured = packets_raw[3]
    stream = b"".join(packets_raw)
    chunk = len(stream) - 9  # a read() boundary that cuts the last packet in half

    packets1, rest = split_packets(stream[:chunk])
    packets2, rest2 = split_packets(rest + stream[chunk:])
    packets = packets1 + packets2
    readings = [pipeline.to_reading(p.apid, p.sequence_count, p.payload) for p in packets if p.apid != IDLE_APID]
    deduped, dups = dedupe(readings)
    ordered, late = reorder(deduped, defaults["max_lateness"])
    gaps = find_sequence_gaps(ordered)
    violations = detect_violations(ordered, defaults["limits"], defaults["persistence"])
    ts_by = {}
    for r in ordered:
        ts_by.setdefault(r.source, []).append(r.ts)
    start, end = min(r.ts for r in ordered), max(r.ts for r in ordered)
    silences = {s: find_silences(ts, defaults["silence_timeout"], end) for s, ts in ts_by.items()}
    rel = {s: reliability_stats(iv, start, end) for s, iv in silences.items()}
    events = [Event(g.source, g.ts, "packet_loss", 1) for g in gaps]
    events += [Event(v.source, v.start_ts, f"{v.channel}_{LEVEL_NAMES[v.level]}", v.level) for v in violations]
    events += [Event(s, a, "silent", 2) for s, iv in silences.items() for a, _ in iv]
    summary = summarize_events(events, by=("code",))

    conn = connect(":memory:")
    first = ingest_run(conn, "demo-run", ordered)
    rows = conn.execute(
        "SELECT * FROM readings WHERE source = 'unit-101' AND ts = 412.0 ORDER BY channel").fetchall()
    second = ingest_run(conn, "demo-run", ordered)

    def key(r):
        return f"{r.source}#{r.seq}"

    return {
        "defaults": {k: _plain(v) for k, v in defaults.items()},
        "featured": {"apid": 101, "seq": 412, "hex": featured.hex(" "),
                     "packet": _plain(decode_ccsds_packet(featured))},
        "payload_format": PAYLOAD.format,
        "arrivals": _plain([{"apid": a, "seq": s, "ts": t, "temp_c": temp} for a, s, t, temp in arrivals]),
        "stream_bytes": len(stream),
        "split": {"chunk": chunk, "first_read_packets": len(packets1), "tail_bytes": len(rest),
                  "second_read_packets": len(packets2), "tail_after": len(rest2)},
        "readings": [_plain(r) for r in readings],
        "dedupe": {"out": [key(r) for r in deduped], "dropped": dups},
        "reorder": {"in": [key(r) for r in deduped], "out": [key(r) for r in ordered], "too_late": late},
        "gaps": _plain(gaps),
        "classified": _plain([
            {"key": key(r), "ts": r.ts, "temp_c": r.channels["temp_c"],
             "level": LEVEL_NAMES[classify(r.channels["temp_c"], defaults["limits"]["temp_c"])]}
            for r in ordered
        ]),
        "violations": _plain(violations),
        "silences": _plain(silences),
        "reliability": _plain(rel),
        "events": _plain(events),
        "summary": _plain(summary),
        "db": {"first": _plain(first), "rows": _plain(rows), "second": _plain(second)},
    }


def dlc_table() -> list[list[int]]:
    from fleetwatch.decode import can_fd_dlc_to_len
    return [[d, can_fd_dlc_to_len(d)] for d in range(16)]



# ------------------------------------------------- L1 / L4 runs of the real code

def _src():
    if str(ROOT) not in sys.path:
        sys.path.insert(0, str(ROOT))


def build_fleet_run() -> dict:
    """One seeded run through the real simulator and pipeline (in-memory SQLite)."""
    _src()
    from fleetwatch.pipeline import run_pipeline
    from fleetwatch.sim import simulate_fleet
    from fleetwatch.store import connect

    units, duration, seed = 20, 1800, 7
    stream = simulate_fleet(units=units, duration_s=duration, seed=seed)
    rep = run_pipeline(stream, connect(":memory:"), "arch-run")
    return {
        "args": {"units": units, "duration_s": duration, "seed": seed},
        "stream_bytes": len(stream),
        "packets": rep.packets,
        "duplicates": rep.duplicates,
        "late_dropped": rep.late_dropped,
        "lost": sum(g.missing for g in rep.gaps),
        "violations": len(rep.violations),
        "silences": sum(len(v) for v in rep.silences.values()),
        "events_by_code": [{"code": s.key[0], "count": s.count, "units": s.units,
                            "worst_severity": s.worst_severity} for s in rep.by_code],
        "events_total": sum(s.count for s in rep.by_code),
        "inserted": rep.ingest.inserted,
        "skipped": rep.ingest.skipped,
    }


def build_isotp() -> dict:
    """UDS 0x19 02 FF over ISO-TP: request, flow control, and a 15-byte 0x59 02 response."""
    _src()
    from fleetwatch import diagnostics, isotp, uds

    request = bytes([0x19, diagnostics.SUB_REPORT_BY_STATUS_MASK, 0xFF])
    records = [(0x012300, 0x09), (0x0A4F11, 0x2F), (0xC10087, 0x08)]
    response = bytes([diagnostics.READ_DTC_RESPONSE_SID, diagnostics.SUB_REPORT_BY_STATUS_MASK, 0xFF])
    for dtc, status in records:
        response += dtc.to_bytes(3, "big") + bytes([status])
    req_frames = isotp.segment(request)
    resp_frames = isotp.segment(response)
    fc = isotp.build_flow_control()
    # Feed the response frames to the real reassembler, then parse it.
    rx = isotp.IsoTpReassembler()
    out = None
    for i, f in enumerate(resp_frames):
        out = rx.feed(f, 0.001 * i)
    assert out == response and not rx.errors
    parsed = uds.parse_uds_response(out)
    mask, recs = diagnostics.parse_read_dtc_by_status_mask(out)
    return {
        "request": request.hex(" "),
        "response": response.hex(" "),
        "response_len": len(response),
        "request_frames": [f.hex(" ") for f in req_frames],
        "response_frames": [f.hex(" ") for f in resp_frames],
        "flow_control": fc.hex(" "),
        "uds": {"positive": parsed.positive, "service": f"0x{parsed.service:02X}"},
        "availability_mask": f"0x{mask:02X}",
        "dtcs": [{"code": r.code, "status_byte": f"0x{s:02X}", "confirmed": r.status.confirmed,
                  "test_failed": r.status.test_failed}
                 for r, (_, s) in zip(recs, records)],
    }


def build_secoc() -> dict:
    """Run the real SecOC sender/receiver through accept, replay, outage and resync."""
    _src()
    from fleetwatch.secoc import SecOcReceiver, SecOcSender

    key, data_id = b"arch-demo-key-16b", 0x123
    tx, rx = SecOcSender(key, data_id), SecOcReceiver(key, data_id)
    p1, p2, p3 = bytes([0x01, 0x2C]), bytes([0x01, 0x2D]), bytes([0x01, 0x2E])
    f1 = tx.protect(p1)
    r1 = rx.verify(f1)
    f2 = tx.protect(p2)
    r2 = rx.verify(f2)
    replay = rx.verify(f1)  # attacker re-sends the first frame
    # Link outage: 40 frames are sent and never received, so the receiver falls behind.
    for _ in range(40):
        tx.protect(p2)
    f_lost = tx.protect(p3)
    after_outage = rx.verify(f_lost)
    counter, tag = tx.resync_message()
    resynced = rx.resync(counter, tag)
    f_next = tx.protect(p3)
    r_next = rx.verify(f_next)
    # The same replay much later: more than one 8-bit counter epoch old.
    for _ in range(600):
        rx.verify(tx.protect(p2))
    ancient = rx.verify(f1)

    def split(frame, payload):
        return {"hex": frame.hex(" "), "data": payload.hex(" "), "fv": frame[len(payload):len(payload) + 1].hex(),
                "mac": frame[len(payload) + 1:].hex()}

    return {
        "fv_bits": 8, "mac_bits": 24, "window": rx.window,
        "frame1": split(f1, p1), "frame2": split(f2, p2),
        "verify1": r1.name, "verify2": r2.name,
        "replay": replay.name, "after_outage": after_outage.name,
        "resync_counter": counter, "resync_ok": resynced, "next": r_next.name,
        "ancient_replay": ancient.name,
    }


def build_fault_trace() -> dict:
    """Drive a real FaultConfinement: errors until bus-off, a few ignored events, recovery."""
    _src()
    from fleetwatch.can_bus import RECOVERY_SEQUENCES, FaultConfinement

    fc = FaultConfinement()
    trace = []

    def rec(event):
        trace.append({"step": len(trace), "event": event, "tec": fc.tec, "rec": fc.rec, "state": fc.state.value})

    rec("start")
    for _ in range(12):
        fc.tx_error(); rec("tx_error")
    for _ in range(4):
        fc.tx_success(); rec("tx_success")
    while fc.state.value != "bus_off":
        fc.tx_error(); rec("tx_error")
    fc.tx_error(); rec("tx_error (ignored, bus-off)")
    early = fc.recover(); rec("recover (too early)")
    fc.observe_recessive_sequences(RECOVERY_SEQUENCES); rec("128 recessive sequences")
    ok = fc.recover(); rec("recover")
    for _ in range(3):
        fc.tx_success(); rec("tx_success")
    # Transition positions in `trace` (the class counts only its own calls, so find them by state change).
    moves = [{"step": b["step"], "old": a["state"], "new": b["state"]}
             for a, b in zip(trace, trace[1:]) if a["state"] != b["state"]]
    assert [(m["old"], m["new"]) for m in moves] == [(t.old.value, t.new.value) for t in fc.transitions]
    return {
        "trace": trace,
        "transitions": moves,
        "recover_too_early": early, "recover_ok": ok,
        "passive_limit": 128, "bus_off_limit": 255,
    }


def load_model() -> dict:
    return json.loads(MODEL.read_text())


# --------------------------------------------------------------------- output

def branch_only(modules: dict[str, dict], base: str = "main") -> list[str]:
    try:
        out = subprocess.run(["git", "ls-tree", "--name-only", base, "fleetwatch/"],
                             cwd=ROOT, capture_output=True, text=True, check=True).stdout
    except (OSError, subprocess.CalledProcessError):
        return []
    on_base = {pathlib.PurePosixPath(p).stem for p in out.split()}
    return sorted(m for m in modules if m not in on_base)


def build_data(with_git: bool = True) -> dict:
    modules = parse_modules()
    data = {
        "modules": modules,
        "flow": trace_flow(modules),
        "sample": build_sample(),
        "dlc": dlc_table(),
        "fleet_run": build_fleet_run(),
        "isotp": build_isotp(),
        "secoc": build_secoc(),
        "fault_trace": build_fault_trace(),
        "system_model": load_model(),
    }
    if with_git:
        data["branch_only"] = branch_only(modules)
    return data


def render(data: dict) -> str:
    # Key order is meaningful (dataclass field order), and already deterministic.
    body = json.dumps(data, indent=1).replace("</", "<\\/")
    return f'{BEGIN}\n<script type="application/json" id="arch-data">\n{body}\n</script>\n{END}'


def embedded(html: str) -> dict:
    m = re.search(re.escape(BEGIN) + r"\s*<script[^>]*>\s*(.*?)\s*</script>\s*" + re.escape(END), html, re.S)
    if not m:
        raise ValueError("generated block not found in docs/architecture.html")
    return json.loads(m.group(1).replace("<\\/", "</"))


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true", help="exit 1 if the embedded data is stale")
    args = ap.parse_args(argv)
    html = HTML.read_text()
    data = build_data()
    if args.check:
        current = embedded(html)
        current.pop("branch_only", None)
        data.pop("branch_only", None)
        if current != json.loads(json.dumps(data)):
            print("docs/architecture.html is out of date: run python scripts/gen_architecture.py")
            return 1
        print("docs/architecture.html is up to date")
        return 0
    start, stop = html.index(BEGIN), html.index(END) + len(END)
    HTML.write_text(html[:start] + render(data) + html[stop:])
    print(f"wrote {HTML.relative_to(ROOT)}: {len(data['modules'])} modules, {len(data['flow'])} flow edges")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
