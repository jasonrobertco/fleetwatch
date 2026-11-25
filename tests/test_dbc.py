import importlib.util
import pathlib

import pytest

from fleetwatch.dbc import decode_message, load_dbc, parse_dbc

ROOT = pathlib.Path(__file__).resolve().parents[1]
DBC = ROOT / "sil" / "messages.dbc"
GOLDEN = ROOT / "sil" / "testdata" / "dbc_golden.txt"

_spec = importlib.util.spec_from_file_location("dbc_codegen", ROOT / "scripts" / "dbc_codegen.py")
codegen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(codegen)

pytestmark = pytest.mark.skipif(not DBC.exists(), reason="sil/ not present")


def golden_cases():
    for line in GOLDEN.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        name, hexbytes, *pairs = line.split()
        yield name, bytes.fromhex(hexbytes), {k: v for k, v in (p.split("=") for p in pairs)}


@pytest.fixture(scope="module")
def db():
    return load_dbc(str(DBC))


def test_parser_reads_every_message_with_both_byte_orders(db):
    assert {m.name for m in db.messages} >= {"PLANT_SENSOR", "VALVE_CMD", "ECU_TELEMETRY", "HARNESS_EVENT"}
    orders = {s.byte_order for m in db.messages for s in m.signals}
    assert orders == {"little", "big"}
    assert any(s.signed for m in db.messages for s in m.signals)
    assert db.by_id(0x100).name == "ECU_TELEMETRY"
    assert db.by_name("HARNESS_EVENT").can_id == 0x7F0
    with pytest.raises(KeyError):
        db.by_id(0x7E0)  # UDS is deliberately not a signal message


def test_golden_vectors_decode_to_the_listed_values(db):
    cases = list(golden_cases())
    assert len(cases) >= 10
    for name, data, expected in cases:
        msg = db.by_name(name)
        got = decode_message(db, msg.can_id, data)
        assert set(got) == set(expected), name
        for sig in msg.signals:
            want = expected[sig.name]
            if sig.scale == 1.0 and sig.offset == 0.0:
                assert got[sig.name] == int(want), (name, sig.name)  # exact, no float rounding
            else:
                assert got[sig.name] == pytest.approx(float(want), abs=sig.scale / 2), (name, sig.name)


def test_decode_message_rejects_short_data(db):
    with pytest.raises(ValueError):
        decode_message(db, 0x100, b"\x00" * 7)


def test_parser_rejects_multiplexed_and_orphan_signals():
    with pytest.raises(ValueError):
        parse_dbc('BO_ 1 A: 8 X\n SG_ S m0 : 0|8@1+ (1,0) [0|0] "" Y\n')
    with pytest.raises(ValueError):
        parse_dbc('SG_ S : 0|8@1+ (1,0) [0|0] "" Y\n')


def test_extended_id_flag_is_stripped():
    db = parse_dbc('BO_ 2147483649 A: 8 X\n SG_ S : 0|8@1+ (1,0) [0|0] "" Y\n')
    assert db.messages[0].can_id == 1


def test_codegen_rejects_overlapping_signals():
    bad = parse_dbc('BO_ 1 A: 8 X\n SG_ S : 0|8@1+ (1,0) [0|0] "" Y\n SG_ T : 4|8@1+ (1,0) [0|0] "" Y\n')
    with pytest.raises(ValueError, match="overlaps"):
        codegen.generate(bad)


def test_generated_header_is_not_stale():
    expected = codegen.generate(parse_dbc(DBC.read_text()))
    assert codegen.HEADER.read_text() == expected, "run: python scripts/dbc_codegen.py"
