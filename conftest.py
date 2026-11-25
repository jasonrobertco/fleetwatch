"""PRACTICE=1 pytest runs the tests against practice/fleetwatch (your stubs) instead of the reference."""
import os
import pathlib
import sys

ROOT = pathlib.Path(__file__).parent
sys.path.insert(0, str(ROOT / "practice" if os.environ.get("PRACTICE") else ROOT))
