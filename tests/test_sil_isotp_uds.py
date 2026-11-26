"""Cross-check of the C++ ISO-TP / UDS server against fleetwatch.isotp, uds and diagnostics.

sil/testdata/isotp_uds_golden.txt lists frames in the order they appear on the bus.
Frames tagged P are what the Python side builds (requests, flow control, the
segmentation of a long payload); frames tagged C are what the C++ ECU must send.
This test checks the file against the Python implementation (the C frames are what
isotp.segment produces for the expected UDS response, and they reassemble and parse
with the Python decoders); sil/tests/diag_test.cpp feeds the P frames to the real C++
ECU and requires its output to equal the C frames byte for byte.

Regenerate the file with: python tests/test_sil_isotp_uds.py
"""
import pathlib

import pytest

from fleetwatch.diagnostics import format_dtc, parse_read_dtc_by_status_mask
from fleetwatch.isotp import IsoTpReassembler, build_flow_control, segment
from fleetwatch.uds import parse_uds_response

ROOT = pathlib.Path(__file__).resolve().parents[1]
GOLDEN = ROOT / "sil" / "testdata" / "isotp_uds_golden.txt"
REQ, RESP = 0x7E0, 0x7E8

# name -> (ECU state, request, expected response). The responses are written out
# from ISO 14229 here, not taken from the C++ side.
UDS_CASES = {
    # No monitor has run yet: every DTC has only testNotCompletedThisOperationCycle (0x40).
    "uds_initial": ("initial", bytes.fromhex("1902FF"),
                    bytes.fromhex("59024F" "01181C40" "01162940" "01280040")),
    "uds_all_pass": ("pass", bytes.fromhex("1902FF"), bytes.fromhex("59024F")),
    # Stuck-sensor DTC confirmed: confirmedDTC | testFailedThisOperationCycle | testFailed.
    "uds_stuck_confirmed": ("stuck", bytes.fromhex("1902FF"), bytes.fromhex("59024F" "0116290B")),
    "uds_nrc_service": ("initial", bytes.fromhex("22F190"), bytes.fromhex("7F2211")),
    "uds_nrc_subfunction": ("initial", bytes.fromhex("1901FF"), bytes.fromhex("7F1912")),
    "uds_nrc_length": ("initial", bytes.fromhex("1902"), bytes.fromhex("7F1913")),
}
LONG_PAYLOAD = bytes((i * 7 + 3) & 0xFF for i in range(130))  # 18 consecutive frames: the sequence wraps


def case_frames(request: bytes, response: bytes) -> list[tuple[str, int, bytes]]:
    """Bus order: request, then the response; a multi-frame response waits for flow control."""
    frames = [("P", REQ, f) for f in segment(request)]
    resp = segment(response)
    frames.append(("C", RESP, resp[0]))
    if len(resp) > 1:
        frames.append(("P", REQ, build_flow_control()))
        frames += [("C", RESP, f) for f in resp[1:]]
    return frames


def build_golden() -> str:
    lines = ["# case lines: state <case> <initial|pass|stuck|none> | resp <case> <hex> | "
             "frame <case> <P|C> <can id hex> <8 bytes hex>",
             "# P = built by the Python side, C = the C++ ECU/endpoint must produce exactly this."]
    for name, (state, req, resp) in UDS_CASES.items():
        lines += [f"state {name} {state}", f"resp {name} {resp.hex()}"]
        lines += [f"frame {name} {who} {cid:X} {f.hex()}" for who, cid, f in case_frames(req, resp)]
    lines += ["state isotp_long none", f"resp isotp_long {LONG_PAYLOAD.hex()}"]
    lines.append(f"frame isotp_long P {REQ:X} {build_flow_control().hex()}")  # sent after the first frame
    lines += [f"frame isotp_long C {RESP:X} {f.hex()}" for f in segment(LONG_PAYLOAD)]
    lines += [f"frame isotp_long P {RESP:X} {f.hex()}" for f in segment(LONG_PAYLOAD)]
    return "\n".join(lines) + "\n"


def parsed():
    cases: dict[str, dict] = {}
    for line in GOLDEN.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        kind, name, *rest = line.split()
        c = cases.setdefault(name, {"frames": []})
        if kind == "frame":
            c["frames"].append((rest[0], int(rest[1], 16), bytes.fromhex(rest[2])))
        else:
            c[kind] = rest[0]
    return cases


def test_golden_file_is_what_the_python_side_builds():
    assert GOLDEN.read_text() == build_golden(), "run: python tests/test_sil_isotp_uds.py"


@pytest.mark.parametrize("name", list(UDS_CASES))
def test_ecu_frames_reassemble_and_decode_with_the_python_decoders(name):
    c = parsed()[name]
    reasm = IsoTpReassembler()
    payload = None
    for t, (who, cid, frame) in enumerate(c["frames"]):
        assert len(frame) == 8
        if who == "C":
            assert cid == RESP
            payload = reasm.feed(frame, t * 0.001) or payload
    assert reasm.errors == []
    assert payload == bytes.fromhex(c["resp"])
    resp = parse_uds_response(payload)
    if name.startswith("uds_nrc"):
        assert not resp.positive and resp.nrc_name
    elif name == "uds_initial":
        mask, records = parse_read_dtc_by_status_mask(payload)
        assert mask == 0x4F
        assert [r.code for r in records] == ["P0118", "P0116", "P0128"]
        assert all(r.status.test_not_completed_this_operation_cycle and not r.status.test_failed
                   for r in records)
    elif name == "uds_stuck_confirmed":
        _, records = parse_read_dtc_by_status_mask(payload)
        assert [(r.code, r.status.confirmed, r.status.test_failed) for r in records] == [("P0116", True, True)]
    else:
        assert parse_read_dtc_by_status_mask(payload) == (0x4F, [])


def test_format_dtc_renders_the_ecu_codes():
    assert [format_dtc(c) for c in (0x0118, 0x0116, 0x0128)] == ["P0118", "P0116", "P0128"]


def test_long_message_reassembles_across_the_sequence_wrap():
    c = parsed()["isotp_long"]
    reasm = IsoTpReassembler()
    cframes = [f for who, _, f in c["frames"] if who == "C"]
    out = None
    for t, f in enumerate(cframes):
        out = reasm.feed(f, t * 0.001) or out
    assert out == LONG_PAYLOAD and reasm.errors == []
    assert [f[0] & 0xF for f in cframes[1:]][14:17] == [15, 0, 1]  # 15 wraps to 0


if __name__ == "__main__":
    GOLDEN.write_text(build_golden())
    print(f"wrote {GOLDEN}")
