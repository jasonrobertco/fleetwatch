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
    refs |= set(re.findall(r'"([a-z_]+\.[A-Za-z_]\w*(?:\.[A-Za-z_]\w*)?)"', html.split("const LAYERS")[1]))
    refs = {r for r in refs if r.split(".")[0] in modules}
    assert len(refs) > 40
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
