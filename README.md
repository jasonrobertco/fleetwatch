# fleetwatch

Telemetry ingestion and fleet health monitoring in plain Python. It decodes CCSDS packets from a simulated fleet, cleans up a lossy link (duplicates, reordering, lost packets), detects limit violations and silent units, computes MTBF, MTTR and availability, summarizes events, and loads everything into SQLite idempotently.

Each stage is one function with its own tests and a design write-up in [docs/DESIGN.md](docs/DESIGN.md) covering edge cases and what changes at production scale.

```
$ python -m fleetwatch --units 20 --minutes 30 --seed 7 --db fleet.db
packets 35779  duplicates dropped 184  too late 0  lost (seq gaps) 345

events by code
  silent         count    1  units   1  worst sev 2
  temp_c_red     count    1  units   1  worst sev 2
  packet_loss    count  341  units  20  worst sev 1
...
units below 100% availability
  unit-100  avail 96.61%  failures 1  MTTR 61s  MTBF 1738s

fleet MTBF 35919s
db: inserted 71190, skipped 0
```

Run it again with the same `--db` and the load is a no-op: `inserted 0, skipped 71190`.

## Stages

| Stage | Function | Question it answers |
|---|---|---|
| Decode | `decode_ccsds_packet`, `split_packets`, `decode_can_signal`, `can_fd_dlc_to_len` | How do you get packets and CAN signals (Intel or Motorola) out of bytes? |
| Ordering | `dedupe`, `reorder`, `find_sequence_gaps` | What if packets arrive twice, late, or not at all? |
| Limits | `detect_violations` | How do you flag bad values without alerting on noise? |
| Reliability | `find_silences`, `reliability_stats`, `fleet_mtbf` | Which units went down, and what's the MTBF? |
| Aggregate | `summarize_events` | Thousands of errors across a fleet. Which matter? |
| Store | `ingest_run` | How do you make an upload safe to retry? |
| Backpressure | `simulate_backpressure` | What happens when data arrives faster than you can process it? |
| CRC | `crc8_sae_j1850`, `crc16_ccitt`, `verify_crc8` | How do you notice a corrupted frame, and what can't a CRC tell you? |
| Fault confinement | `FaultConfinement` | How does a CAN node take itself off the bus when it keeps failing? |
| Bus monitor | `BusMonitor` | Which cyclic CAN messages went quiet, and how steady is each one? |
| DTC status | `decode_dtc_status`, `parse_read_dtc_by_status_mask`, `format_dtc` | What fault codes does an ECU report, and are they still active? |
| ISO-TP | `IsoTpReassembler`, `segment`, `build_flow_control` | How do messages longer than 8 bytes cross a CAN bus? |
| UDS | `parse_uds_response`, `SecurityAccessServer` | How do you read diagnostic replies and unlock an ECU safely? |
| SecOC | `SecOcSender`, `SecOcReceiver` | How do you authenticate bus messages and reject replays? |
| DBC | `parse_dbc`, `decode_message` | How do you describe signals once and share them between a simulator and a checker? |
| Firmware | `verify_update` | In what order do you check an update before installing it? |

## SIL harness (C++, in progress)

`sil/` is a software-in-the-loop harness: real controller code will run against a simulated plant over a virtual CAN bus, and fleetwatch will check the logged traffic against written requirements. Phase A (this directory so far) is the foundation:

- `sil/messages.dbc` is the single source of truth for signals. `scripts/dbc_codegen.py` generates the C++ pack/unpack code and `fleetwatch/dbc.py` decodes the same file in Python. Golden vectors in `sil/testdata/` are checked from both languages.
- Clocks and a cyclic-executive scheduler: a simulated clock for bit-identical deterministic runs, a CLOCK_MONOTONIC clock for real-time runs, per-task release-to-start jitter and deadline-miss counts.
- A virtual CAN bus with bit-time frame lengths, ID arbitration and the same TEC/REC fault confinement as `fleetwatch/can_bus.py`, a `candump -L` logger, and a SocketCAN backend (Linux only).

```
cd sil
cmake --preset debug && cmake --build build-debug && ctest --test-dir build-debug --output-on-failure
```

Needs CMake 3.20+, Ninja and a C++20 compiler; GoogleTest v1.15.2 is fetched at configure time. The `sanitize` preset adds AddressSanitizer and UBSan.

## Run

Python 3.10+, no dependencies outside the standard library. Tests use pytest.

```
pip install pytest
pytest
python -m fleetwatch --help
```

## Architecture map

Open `docs/architecture.html` in a browser (double-click works, no server or network needed). It is a zoomable system design: start at the whole fleet and click down through the pipeline, one vehicle, the valve ECU and the wire (CAN frame, UDS over ISO-TP, SecOC, fault confinement) to the code map. A fault overlay traces where each kind of fault is detected and where it is not. The boxes and paths come from `docs/system_model.json`.

The data in the page is generated from the code. After changing a module, run:

```
python scripts/gen_architecture.py
```

`tests/test_architecture.py` fails if the page is out of date or refers to a function that no longer exists.

## Practice mode

Blank out any function and reimplement it against the tests:

```
python scripts/make_practice.py reorder find_sequence_gaps
PRACTICE=1 pytest tests/test_ordering.py
```

Methods are blanked with `Class.method` names, e.g. `python scripts/make_practice.py IsoTpReassembler.feed`. A bare name such as `feed` matches that method in every class.
