"""docs/architecture.html must match the code it describes.

If this fails after you change a module, run:  python scripts/gen_architecture.py
"""
import importlib.util
import json
import os
import pathlib
import re

import pytest

ROOT = pathlib.Path(__file__).resolve().parents[1]
_spec = importlib.util.spec_from_file_location("gen_architecture", ROOT / "scripts" / "gen_architecture.py")
gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gen)

# The walkthrough sample runs the real stage functions, which are stubs in practice mode.
pytestmark = pytest.mark.skipif(bool(os.environ.get("PRACTICE")), reason="reference code only")

REF = re.compile(r"fn:([A-Za-z_]\w*(?:\.[A-Za-z_]\w*)+)")


@pytest.fixture(scope="module")
def html():
    return gen.HTML.read_text()


def test_embedded_data_matches_code(html):
    embedded = gen.embedded(html)
    embedded.pop("branch_only", None)  # depends on git state, not on the code
    fresh = json.loads(json.dumps(gen.build_data(with_git=False)))
    assert embedded == fresh, "docs/architecture.html is stale: run python scripts/gen_architecture.py"


def _resolves(modules, ref):
    mod, sym, *rest = ref.split(".")
    m = modules.get(mod)
    if m is None:
        return False
    s = next((x for x in m["symbols"] + m["constants"] if x["name"] == sym), None)
    if s is None:
        return False
    if not rest:
        return True
    return any(x["name"] == rest[0] for x in s.get("methods", []) + s.get("fields", []))


def test_hand_written_references_exist(html):
    modules = gen.embedded(html)["modules"]
    refs = set(REF.findall(html)) | set(re.findall(r'data-ref="([^"]+)"', html))
    refs |= set(re.findall(r'"([a-z_]+\.[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)?)"', html.split("const WALK_LEDE")[1]))
    refs = {r for r in refs if r.split(".")[0] in modules}
    assert len(refs) > 30
    missing = sorted(r for r in refs if not _resolves(modules, r))
    assert not missing, f"architecture.html refers to code that doesn't exist: {missing}"


def test_design_links_resolve(html):
    for name, m in gen.embedded(html)["modules"].items():
        for section in m["design"]:
            assert section["title"], f"{name}: DESIGN.md has no section #{section['anchor']}"


def test_flow_follows_the_pipeline(html):
    edges = {(e["from"], e["to"]) for e in gen.embedded(html)["flow"]}
    for edge in [("decode", "ordering"), ("ordering", "limits"), ("ordering", "reliability"),
                 ("limits", "aggregate"), ("reliability", "aggregate"), ("ordering", "store")]:
        assert edge in edges


# ------------------------------------------------------------------ system model
#
# docs/system_model.json is written by hand: boxes, edges, sequence diagrams, fault paths and
# the module -> level map. These tests keep it honest about the code and about its own layout.

CHAR_W = 7.2   # estimated width of one character, px, at the 11-12.5 px sizes the page uses
PAD = 16       # left + right padding inside a box
PILL_W = lambda t: round(len(t) * 6.2 + 12)


@pytest.fixture(scope="module")
def data(html):
    return gen.embedded(html)


@pytest.fixture(scope="module")
def model():
    return json.loads(gen.MODEL.read_text())


def tpl(text, data):
    """Same {a.b.*.c} expansion as the page."""
    def one(m):
        v = data
        parts = m.group(1).split(".")
        for i, p in enumerate(parts):
            if p == "*":
                rest = parts[i + 1:]
                out = []
                for x in v:
                    for k in rest:
                        x = x[k]
                    out.append(x)
                return ", ".join(map(str, out))
            v = v[int(p)] if isinstance(v, list) else v[p]
        return {True: "True", False: "False"}.get(v, str(v)) if isinstance(v, bool) else str(v)
    return re.sub(r"\{([\w.*]+)\}", one, text)


def items(level):
    return [*level.get("boxes", []), *level.get("edges", []), *level.get("messages", []), *level.get("elements", [])]


def _py_resolves(modules, ref):
    mod, *rest = ref.split(".")
    if mod not in modules:
        return False
    return not rest or _resolves(modules, ref)


def _all_impls(model):
    for lv in model["levels"].values():
        for it in items(lv):
            for i in it.get("impl", []):
                yield f"{lv['id']}.{it['id']}", i
            for f in it.get("fn", []):
                yield f"{lv['id']}.{it['id']}.fn", {"lang": "py", "ref": f}
    for f in model["faults"]:
        for n, st in enumerate(f["steps"]):
            for i in st.get("impl", []):
                yield f"fault {f['id']} step {n + 1}", i


def test_model_is_embedded_verbatim(html, model):
    assert gen.embedded(html)["system_model"] == model


def test_model_code_references_exist(data, model):
    modules = data["modules"]
    missing = []
    n = 0
    for where, i in _all_impls(model):
        if i["lang"] == "py":
            n += 1
            if not _py_resolves(modules, i["ref"]):
                missing.append((where, i["ref"]))
        elif i["lang"] == "cpp":
            # C++ files live on the sil branch; only check the ones that exist on this checkout.
            f = ROOT / i["file"]
            if f.exists() and i.get("symbol") and i["symbol"] not in f.read_text():
                missing.append((where, f"{i['file']}:{i['symbol']}"))
        else:
            missing.append((where, f"unknown lang {i['lang']}"))
    assert n > 5
    assert not missing, f"system_model.json names code that does not exist: {missing}"


def test_every_module_in_exactly_one_level(data, model):
    levels = model["module_levels"]
    flat = [m for mods in levels.values() for m in mods]
    assert sorted(flat) == sorted(data["modules"]), "every module must be assigned to exactly one level"
    assert len(flat) == len(set(flat))
    assert set(levels) <= {"l0", "l1", "l2", "l3", "l4", "l5"}


def test_levels_and_narrow_lists_are_complete(model):
    assert list(model["levels"]) == model["level_order"]
    for lid, lv in model["levels"].items():
        ids = [i["id"] for i in items(lv)]
        assert len(ids) == len(set(ids)), f"{lid}: duplicate ids"
        if lv["parent"]:
            assert lv["parent"]["level"] in model["levels"]
        for i in items(lv):
            if i.get("child"):
                assert i["child"] in model["levels"], f"{lid}.{i['id']}: unknown child level"
        want = [i["id"] for i in (lv.get("boxes") or lv.get("messages") or lv.get("elements") or [])]
        assert sorted(lv["narrow_order"]) == sorted(want), f"{lid}: narrow_order must list every box once"
    # ids that equal a route would make the browser scroll to them on load
    clash = {i["id"] for lv in model["levels"].values() for i in items(lv)} & set(model["level_order"])
    assert not clash


def test_fault_paths(model):
    if not model["faults"]:
        pytest.skip("fault overlay not in the model yet")
    names = {f["id"] for f in model["faults"]}
    assert names == {"sensor_stuck", "packet_loss", "silent", "bus_off", "replay", "dtc_confirmed"}
    for f in model["faults"]:
        for n, st in enumerate(f["steps"], 1):
            lv = model["levels"][st["level"]]
            assert st["target"] in {i["id"] for i in items(lv)}, f"{f['id']} step {n}: no {st['target']} on {st['level']}"
    for f in model["faults"]:
        if f["id"] in {"sensor_stuck", "packet_loss", "bus_off", "replay", "dtc_confirmed"}:
            assert any(s.get("gap") for s in f["steps"]), f"{f['id']} must show where the path breaks"


def _px(v):
    return v * 20


def _box_lines(b, data):
    lines = [tpl(b["name"], data)] + [tpl(s, data) for s in b.get("sub", [])]
    for s in b.get("stat", []):
        if s == "@codes":
            lines += [f"{c['code']} {c['count']}" for c in data["fleet_run"]["events_by_code"][:4]]
        else:
            lines.append(tpl(s, data))
    return lines


def _rects_overlap(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def _seg_hits(rect, p, q):
    x0, y0, x1, y1 = rect
    sx0, sx1 = sorted((p[0], q[0]))
    sy0, sy1 = sorted((p[1], q[1]))
    return sx0 < x1 and sx1 > x0 and sy0 < y1 and sy1 > y0


def _label_box(e):
    pts = [(_px(x), _px(y)) for x, y in e["route"]]
    segs = list(zip(pts, pts[1:]))
    a, b = max(segs, key=lambda s: abs(s[1][0] - s[0][0]) + abs(s[1][1] - s[0][1]))
    w = len(e["label"]) * CHAR_W
    length = abs(b[0] - a[0]) + abs(b[1] - a[1])
    if a[1] == b[1]:
        cx = (a[0] + b[0]) / 2
        return (cx - w / 2, a[1] - 19, cx + w / 2, a[1] - 5), length, True
    cy = (a[1] + b[1]) / 2
    if e.get("label_side") == "left":
        return (a[0] - 8 - w, cy - 7, a[0] - 8, cy + 7), length, False
    return (a[0] + 8, cy - 7, a[0] + 8 + w, cy + 7), length, False


DIAGRAMS = ["l0", "l1", "l2", "l3"]


@pytest.mark.parametrize("lid", DIAGRAMS)
def test_diagram_geometry(lid, data, model):
    if lid not in model["levels"]:
        pytest.skip("level not in the model yet")
    lv = model["levels"][lid]
    W, H = _px(lv["canvas"]["w"]), _px(lv["canvas"]["h"])
    boxes = {b["id"]: b for b in lv["boxes"]}
    rect = {i: (_px(b["x"]), _px(b["y"]), _px(b["x"] + b["w"]), _px(b["y"] + b["h"])) for i, b in boxes.items()}
    problems = []
    for i, r in rect.items():
        b = boxes[i]
        if r[0] < 0 or r[1] < 12 or r[2] > W or r[3] > H:
            problems.append(f"{i}: outside canvas")
        lines = _box_lines(b, data)
        for t in lines:
            if len(t) * CHAR_W + PAD > r[2] - r[0]:
                problems.append(f"{i}: text {t!r} wider than the box")
        need = 30 if len(lines) == 1 else 38 + 15 * (len(lines) - 2) + 8
        if r[3] - r[1] < need:
            problems.append(f"{i}: too short for {len(lines)} lines")
        pills = sum(PILL_W(t) + 4 for t in (["planned"] if b["kind"] == "planned" else [])
                    + (["sim"] if b.get("sim") else ["py"] if any(x["lang"] == "py" for x in b.get("impl", [])) else []))
        if pills + 16 > r[2] - r[0]:
            problems.append(f"{i}: badges do not fit")
    ids = list(rect)
    for n, a in enumerate(ids):
        for b in ids[n + 1:]:
            if _rects_overlap(rect[a], rect[b]):
                problems.append(f"{a} overlaps {b}")
    for n in lv.get("notes", []):
        t = tpl(n["text"], data)
        r = (_px(n["x"]), _px(n["y"]) - 12, _px(n["x"]) + len(t) * CHAR_W, _px(n["y"]) + 3)
        if r[2] > W or r[1] < 0:
            problems.append(f"note {t[:20]!r} outside canvas")
        problems += [f"note overlaps {i}" for i, rr in rect.items() if _rects_overlap(r, rr)]
    segs_all = []
    for e in lv["edges"]:
        pts = [(_px(x), _px(y)) for x, y in e["route"]]
        for p, q in zip(pts, pts[1:]):
            if p[0] != q[0] and p[1] != q[1]:
                problems.append(f"{e['id']}: diagonal segment")
            segs_all.append((e["id"], p, q))
            for i, r in rect.items():
                if _seg_hits(r, p, q):
                    problems.append(f"{e['id']}: passes through {i}")
        for end, pt in (("from", pts[0]), ("to", pts[-1])):
            r = rect[e[end]]
            on = (r[0] <= pt[0] <= r[2] and r[1] <= pt[1] <= r[3]) and (pt[0] in (r[0], r[2]) or pt[1] in (r[1], r[3]))
            if not on:
                problems.append(f"{e['id']}: {end} end is not on the {e[end]} border")
        if e["label"]:
            lb, length, horiz = _label_box(e)
            if horiz and len(e["label"]) * CHAR_W + 8 > length:
                problems.append(f"{e['id']}: label wider than its segment")
            if lb[0] < 0 or lb[1] < 0 or lb[2] > W or lb[3] > H:
                problems.append(f"{e['id']}: label outside canvas")
            problems += [f"{e['id']}: label on top of {i}" for i, r in rect.items() if _rects_overlap(lb, r)]
            e["_lb"] = lb
    labelled = [e for e in lv["edges"] if e["label"]]
    for n, a in enumerate(labelled):
        for b in labelled[n + 1:]:
            if _rects_overlap(a["_lb"], b["_lb"]):
                problems.append(f"labels of {a['id']} and {b['id']} overlap")
        for eid, p, q in segs_all:
            if eid != a["id"] and _seg_hits(a["_lb"], p, q):
                problems.append(f"label of {a['id']} sits on arrow {eid}")
    assert not problems, problems


@pytest.mark.parametrize("lid", ["l4-uds", "l4-secoc"])
def test_sequence_geometry(lid, data, model):
    if lid not in model["levels"]:
        pytest.skip("level not in the model yet")
    lv = model["levels"][lid]
    W, H = _px(lv["canvas"]["w"]), _px(lv["canvas"]["h"])
    lifelines = {l["id"]: l for l in lv["lifelines"]}
    xs = sorted(_px(l["x"]) for l in lifelines.values())
    problems = []
    for l in lifelines.values():
        w = _px(l["w"])
        if len(l["name"]) * CHAR_W + PAD > w:
            problems.append(f"{l['id']}: name wider than its head box")
        if _px(l["x"]) - w / 2 < 0 or _px(l["x"]) + w / 2 > W:
            problems.append(f"{l['id']}: head outside canvas")
    heads = sorted((_px(l["x"]) - _px(l["w"]) / 2, _px(l["x"]) + _px(l["w"]) / 2) for l in lifelines.values())
    problems += [f"heads overlap" for a, b in zip(heads, heads[1:]) if a[1] > b[0]]
    last = None
    for m in lv["messages"]:
        y = _px(m["y"])
        if last is not None and y - last < 70:
            problems.append(f"{m['id']}: closer than 3.5 grid rows to the previous message")
        last = y
        label = tpl(m["label"], data)
        x1, x2 = _px(lifelines[m["from"]]["x"]), _px(lifelines[m["to"]]["x"])
        texts = [label] + list(m.get("fn", []))
        if x1 == x2:
            nxt = [x for x in xs if x > x1]
            room = (nxt[0] if nxt else W) - x1 - 46 - 10
            for t in texts:
                if len(t) * CHAR_W > room:
                    problems.append(f"{m['id']}: {t!r} runs into the next lifeline")
        elif len(label) * CHAR_W + 16 > abs(x2 - x1):
            problems.append(f"{m['id']}: label wider than the arrow")
        if y + 40 > H:
            problems.append(f"{m['id']}: outside canvas")
    assert not problems, problems


def test_fault_chart_inputs(data, model):
    if "l4-fault" not in model["levels"]:
        pytest.skip("level not in the model yet")
    lv = model["levels"]["l4-fault"]
    trace = data["fault_trace"]
    states = [p["state"] for p in trace["trace"]]
    assert {"error_active", "error_passive", "bus_off"} <= set(states)
    assert max(p["tec"] for p in trace["trace"]) <= 300, "chart is scaled to TEC 300"
    assert len(trace["transitions"]) == 3
    assert {e["id"] for e in lv["elements"]} >= {"f_active", "f_passive", "f_busoff", "f_ignored", "f_recover"}
    assert any("ignored" in p["event"] for p in trace["trace"])


def test_generated_runs_say_what_the_code_does(data):
    run = data["fleet_run"]
    assert run["args"] == {"units": 20, "duration_s": 1800, "seed": 7}
    assert run["packets"] > 0 and run["inserted"] > 0
    assert sum(c["count"] for c in run["events_by_code"]) == run["events_total"]
    assert len(run["events_by_code"]) <= 4
    secoc = data["secoc"]
    assert secoc["verify1"] == "OK" and secoc["replay"] in {"REPLAY", "OUT_OF_WINDOW"}
    iso = data["isotp"]
    assert iso["response_frames"][0].startswith("10 0f") and iso["flow_control"].startswith("30 00 00")
    assert len(iso["response_frames"]) == 3
