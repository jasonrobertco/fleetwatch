# Design notes

One section per stage. Each covers the problem, the approach, the edge cases that make it harder than it looks, and what changes at production scale.

Data flow:

```
bytes ─► split_packets ─► decode ─► dedupe ─► reorder ─► seq gaps ─┐
                                                       ├► limits ───┼► events ─► summarize
                                                       └► silences ─┘              │
                                                          └► MTBF/MTTR/avail       ▼
                                                     ingest_run (idempotent) ─► SQLite
```

The vehicle-network stages (sections 8-15) sit beside the pipeline, on the other side of the same decode step. They cover the in-vehicle bus rather than the telemetry link:

```
CAN frame ─► CRC check ─► decode_can_signal ─► BusMonitor / FaultConfinement
    │
    └─► ISO-TP reassembly ─► UDS (DTC status, SecurityAccess) ─► firmware update checks
    └─► SecOC verify (authenticity + freshness) in front of any of the above
```

---

## 1. Decode

`decode_ccsds_packet`, `split_packets`, `decode_can_signal`, `can_fd_dlc_to_len`, `len_to_can_fd_dlc` in `decode.py`

**Problem.** Raw bytes in, typed fields out. CCSDS is the space packet standard: a 6-byte primary header (version, type, APID, sequence count, length) then the data. CAN frames carry several signals packed at arbitrary bit offsets, described by a DBC file.

**Approach.** Read the header as big-endian 16-bit words and pull fields out with shifts and masks. The length field stores `length - 1`. For CAN, read the whole frame as one little-endian integer, shift right by the start bit, mask to the signal length, apply two's complement if signed, then `raw * scale + offset`. Motorola (big-endian) signals collect bits MSB-first starting at `start_bit`, walking down within a byte and then jumping to bit 7 of the next byte. CAN FD DLCs above 8 map to 12, 16, 20, 24, 32, 48, 64 bytes through a lookup table, and the inverse picks the smallest DLC that fits.

**Edge cases.**
- A socket or file gives you a stream, not messages. `split_packets` uses the length field to find each packet's end and returns any partial tail so the caller can prepend it to the next read. Getting this wrong is the classic "works on my machine, breaks under load" bug, because small test writes arrive whole and real traffic gets split.
- Truncated packets raise instead of returning garbage.
- APID 2047 is idle fill and gets skipped.
- APIDs are unique per spacecraft only. Across a fleet you key on (spacecraft ID, APID). Here each unit gets its own APID to keep it simple.
- CAN Motorola (big-endian) signals use a sawtooth bit numbering in DBC files: the start bit is the MSB, and after bit 0 of a byte the next bit is bit 7 of the *next* byte. Intel start bits are the LSB, which is why the same start number means different things per byte order. Both orders share the same bounds check (a signal that walks off the end of the frame raises).
- CAN FD DLCs are not linear above 8 (9 means 12 bytes, 15 means 64). `len_to_can_fd_dlc` rounds up, so the sender pads; rounding down would silently truncate data.

**At scale.** Corrupted length fields can make you skip or swallow good packets. Real links add a sync marker and CRC at the frame layer so you can resynchronize. Decoding is CPU bound and parallel per stream.

**In one line.** "The length field is how you frame a stream. If you treat each read() as one packet, you'll be right in testing and wrong in production."

---

## 2. Ordering

`dedupe`, `reorder`, `find_sequence_gaps` in `ordering.py`

**Problem.** Links drop, duplicate, and reorder packets. Every stage downstream assumes a clean, time-ordered stream.

**Approach.**
- `dedupe`: set of `(source, seq, ts)`. Sequence alone is not a key because it wraps every 16384 packets.
- `reorder`: min-heap on event time plus a watermark (`newest ts seen - max_lateness`). Anything older than the watermark is released in order. Anything arriving older than what was already released is counted as too late.
- `find_sequence_gaps`: per source, `step = (seq - prev) mod 16384`. Step 1 is normal, 0 is a duplicate, above half the space is a late packet, anything else is `step - 1` lost.

**Edge cases.**
- Wraparound: 16383 to 0 is a step of 1.
- Event time vs arrival time. Limits, silences and MTBF all use the time the sample was taken. Arrival time only tells you about the link.
- Gap detection runs after reorder, so a late packet that was dropped counts as lost. That's correct: it never reached the consumer.
- `max_lateness` is a tradeoff. Bigger means fewer drops and more delay before anything downstream sees data.

**At scale.** The dedupe set grows forever. In production you only keep keys newer than the watermark, or use a Bloom filter. Sequence counters also reset when a unit reboots, which looks like a huge gap or a late packet; a boot counter or session ID in the key fixes it.

**In one line.** "I separate event time from arrival time and use a watermark. Late data within the window gets reordered, later than that gets counted, not silently merged."

---

## 3. Limits

`classify`, `detect_violations` in `limits.py`

**Problem.** Flag out-of-limit telemetry without alerting on every noisy sample.

**Approach.** Yellow/red limits per channel. A violation opens only after `persistence` consecutive bad samples and closes on the first good one. Output is intervals (start, end, worst level), not one event per sample.

**Edge cases.**
- Debounce: one spike is noise, three in a row is real.
- NaN is treated as red. A dead sensor is a failure, and NaN compares false against everything, so a naive check silently passes it.
- Open violations at end of data keep `end_ts = None` instead of being dropped.
- Limits are inclusive.

**At scale.** Persistence counts samples, so it means different time spans on 1 Hz and 100 Hz channels; count time instead when rates differ. Add hysteresis (clear only after N good samples) to stop flapping right at the edge. Limits often depend on mode (a heater on vs off), so real systems select a limit set by state.

**In one line.** "Alert fatigue is a design problem. I turn samples into intervals with a persistence threshold, so one violation is one event no matter how long it lasts."

---

## 4. Reliability

`find_stale_sources`, `find_silences`, `reliability_stats`, `fleet_mtbf` in `reliability.py`

**Problem.** Detect units that stop reporting, then compute MTBF, MTTR and availability.

**Definitions.**
- MTBF = uptime / failures. Higher is better.
- MTTR = downtime / failures. Lower is better.
- Availability = uptime / window = MTBF / (MTBF + MTTR).
- 99.9% is about 8.8 hours down per year, 99.99% is about 53 minutes.

**Approach.** A silence is any gap between consecutive timestamps longer than the timeout. Outages are clipped to the window, open outages run to the window end, and overlapping outages merge into one failure.

**Edge cases.**
- Two views of the same thing. `find_stale_sources` is the live dashboard question (who is quiet right now). `find_silences` is the historical one (when was each unit down).
- A unit that never reported is worse than one that stopped; it comes back as infinite silence.
- Zero failures means infinite MTBF, so fleet MTBF pools total uptime over total failures. Averaging per-unit MTBFs breaks.
- Silence isn't always failure. The unit could be fine and the link down. You need a second signal (link status, ground station logs) to tell them apart.

**At scale.** The timeout should come from each source's expected rate, not one global number. Live staleness checks run on a timer against a last-seen table, not by scanning history.

**In one line.** "MTBF only means something if you define failure first. Here it's silence longer than the timeout, merged across detectors so one fault isn't counted twice."

---

## 5. Aggregate

`summarize_events` in `aggregate.py`

**Problem.** Thousands of events per hour across a fleet. An engineer needs the top 5.

**Approach.** Filter, group by any fields, count, distinct units, first/last seen, worst severity, then rank by severity then count. One pass, memory proportional to number of groups, so it works on a stream. The docstring has the equivalent SQL.

**Edge cases.**
- Group key is configurable: by (unit, code) to find bad units, by code to find fleet-wide problems.
- "Units affected" matters more than raw count. 500 events from one unit is a broken unit; 5 events across 5 units might be a software bug.

**At scale.** This is a `GROUP BY` in the database or a windowed aggregation in a stream processor. For distinct counts over huge cardinality use HyperLogLog.

**In one line.** "I always ask what an error means first, then filter early so the expensive work only runs on what matters."

---

## 6. Store

`ingest_run` in `store.py`

**Problem.** Load test data into a database so that rerunning the upload is safe and a crash halfway through doesn't leave duplicates or a half-loaded run that looks complete.

**Approach.**
- Primary key `(run_id, source, channel, ts)` plus `INSERT OR IGNORE`, so inserting the same row twice is a no-op.
- A `runs` table with status `loading` / `complete` and a content fingerprint.
- Same run ID and same data, complete: return immediately. Still `loading`: a previous load crashed, so resume. Different data under the same run ID: refuse with `RunConflictError`.
- Commit per batch so a huge file isn't one giant transaction.

**Edge cases.**
- The fingerprint ignores arrival order, so the same data in a different order is the same run.
- Readers should filter on `status = 'complete'` so they never see a half-loaded run.

**At scale.** Postgres uses `ON CONFLICT DO NOTHING`. Hashing the full content means reading it all first; for huge files hash the source file instead. A time-series database partitions by time, which matters once you're past millions of rows.

**In one line.** "Idempotency is a key you control plus a write that ignores repeats. Retries are guaranteed in distributed systems, so the write has to be safe to repeat."

---

## 7. Backpressure

`simulate_backpressure` in `backpressure.py`

**Problem.** Data arrives faster than you can process it. Something has to give.

**Approach.** A deterministic tick simulation of a bounded queue under three policies, so the tradeoff shows up as numbers instead of flaky thread timing.

| Policy | Loses data | Memory | Latency | Use when |
|---|---|---|---|---|
| block | no | grows upstream | grows | every sample matters (test data for a report) |
| drop_newest | yes, fresh | bounded | bounded | history matters more than now |
| drop_oldest | yes, stale | bounded | lowest | live dashboard, only current state matters |

**Edge cases.**
- "Block" doesn't remove the problem, it moves the queue to the producer. If the producer is a satellite pass or a sensor, it can't wait.
- If average arrival rate exceeds service rate, no queue size helps. Queues absorb bursts, they don't fix throughput.

**At scale.** Add consumers (horizontal scaling), put a durable log like Kafka in front so nothing is lost while consumers catch up, or downsample at the edge.

**In one line.** "The first question is whether the overload is a burst or sustained. A queue fixes bursts. Sustained overload needs more consumers or less data."

---

## 8. CRC

`crc8_sae_j1850`, `crc16_ccitt`, `verify_crc8` in `crc.py`

**Problem.** Bits flip on a wire. A receiver needs a cheap way to notice a damaged frame before acting on it.

**Approach.** A CRC treats the message as a big binary polynomial and keeps the remainder after dividing by a fixed generator polynomial. The bitwise loop is: xor the next byte into the register, then for each of 8 bits shift left and xor in the polynomial if the top bit fell off. CRC-8/SAE-J1850 (poly 0x1D, init 0xFF, xorout 0xFF) and CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF, xorout 0) are checked against the standard value for `b"123456789"` (0x4B and 0x29B1). `verify_crc8` treats the last byte of a frame as the CRC of the rest.

**Edge cases.**
- Empty input is valid and returns a defined value (`init ^ xorout`). `verify_crc8` on zero bytes raises, because there is no CRC byte to compare.
- Any single-bit flip is always caught, and so is any burst no longer than the CRC width. Longer corruption slips through with probability about 2^-width, so an 8-bit CRC lets 1 in 256 random corruptions pass.
- Init 0xFF matters: with init 0 a run of leading zero bytes would not change the CRC, so dropped or added leading zeros would go unnoticed.
- A CRC is linear and has no secret. It detects accidental corruption, not tampering: an attacker who changes the payload simply recomputes the CRC. Authenticity needs a keyed MAC, which is what SecOC adds (see section 14).

**Where each is used.** CRC-8 J1850 shows up in AUTOSAR E2E profiles (a CRC plus an alive counter in the payload, so a stuck sender or a repeated frame is also caught). CRC-16 CCITT is the frame error control field on CCSDS telemetry frames, which is the same job one layer below the packets decoded in section 1: it lets a receiver resynchronize and discard a damaged frame.

**At scale.** Real implementations use a 256-entry lookup table (one lookup per byte) or hardware CRC units. The table version computes exactly the same function; the bitwise one is kept here because it is readable.

**In one line.** "A CRC detects accidental corruption cheaply, but it has no key, so it says nothing about who sent the message. That's the gap a MAC fills."

---

## 9. Fault confinement

`FaultConfinement` in `can_bus.py`

**Problem.** One broken CAN node that keeps corrupting frames can drown the whole bus in error frames. The protocol needs the faulty node to take itself off the bus without a central referee.

**Approach.** Each node keeps two counters, a transmit error counter (TEC) and a receive error counter (REC). A transmit error adds 8, a receive error adds 1, each good frame subtracts 1 (floor 0). The state is derived from the counters after every event: error-active (both below 128, may send active error flags), error-passive (either at 128 or more, must be quieter), bus-off (TEC above 255, stops transmitting). Every state change is appended to a list as `(step, old, new)`.

**Edge cases.**
- Boundaries: 16 transmit errors give TEC 128 (passive), 32 give TEC 256 (bus-off). TEC 255 is still passive.
- Only TEC can cause bus-off. A node that merely hears bad frames (REC) becomes passive and stops there, because it is probably the victim, not the culprit.
- The spec lets REC fall to anywhere in 119..127 after a good frame once it was above 127. I clamp to 127, which keeps the model deterministic.
- Bus-off is sticky. Good frames cannot arrive because the node is silent, and any events fed in are ignored (the step index still advances). Recovery needs 128 occurrences of 11 recessive bits, modelled by `observe_recessive_sequences(n)` then `recover()`, which resets both counters to 0.

**At scale.** A fleet monitor cannot read these counters from the bus directly; many ECUs expose them over diagnostics or log the transition. Counting bus-off events per vehicle and per ECU is a strong early-warning signal for a loose connector or failing transceiver. Automatic recovery can mask a real fault, so production stacks usually limit the number of fast restarts.

**In one line.** "Failing to send costs eight times more than failing to hear, so a broken transmitter silences itself before it takes the bus down with it."

---

## 10. Bus monitor

`BusMonitor` in `can_bus.py`

**Problem.** A CAN bus carries dozens of cyclic messages, each with its own period. A dead sensor shows up as one message ID going quiet while the bus as a whole looks busy.

**Approach.** A table of expected periods per ID. Each frame updates that ID's last timestamp and a running gap statistic. `check(now)` returns every ID silent for longer than `timeout_factor x period` (default 3x, so a single lost frame is tolerated). Per-ID stats are count, mean period, jitter (std dev of the gaps), min gap and max gap. Mean and variance come from Welford's online algorithm: keep `n`, `mean`, and `m2`, and for each new gap update `delta = x - mean; mean += delta / n; m2 += delta * (x - mean)`. Memory is constant per ID however long the capture runs, and it avoids the cancellation error of the naive `E[x^2] - E[x]^2`.

**Edge cases.**
- An expected ID that never appears is measured from the monitor's start time, otherwise a completely dead message would never be reported.
- IDs not in the table are counted separately (`unknown_ids`). They are not errors in the stats, but a new ID on a closed bus is worth a look (a new ECU, or someone's diagnostic tool).
- Out-of-order timestamps: the frame is ignored and counted in `out_of_order`. Accepting it would create a negative gap and corrupt the jitter number. A duplicate timestamp is accepted as a gap of 0.
- The timeout comparison is strict, so silence of exactly 3 periods is not yet late.
- Jitter is the population std dev. With fewer than two frames there is no gap, so mean and jitter are `None` rather than a made-up zero.

**Relation to `find_stale_sources`.** That function asks one question with one timeout per unit: has this unit reported recently. Here the timeout is derived from each message's own period, so a 10 ms message is declared dead after 30 ms while a 1 s message gets 3 s. The shape of the check is the same (last seen vs now, never seen is worst); the period table is what makes it fit a bus.

**At scale.** Real captures run at tens of thousands of frames per second, so the per-frame work must stay O(1), which is why nothing stores samples. Periods come from the DBC file's cycle times. Event-triggered messages have no fixed period and need either a maximum interval or to be left out of the table.

**In one line.** "Each message has its own heartbeat, so the timeout is a multiple of that message's period, and the statistics are computed online so memory doesn't grow with the capture."

---

## 11. DTC status

`decode_dtc_status`, `format_dtc`, `parse_read_dtc_by_status_mask` in `diagnostics.py`

**Problem.** When an ECU detects a fault it stores a diagnostic trouble code (DTC) with a status byte. A fleet tool reads these over UDS and needs to turn raw bytes into "what is wrong, and is it still wrong".

**Approach.** The status byte is eight independent flags (ISO 14229): testFailed (bit 0), testFailedThisOperationCycle, pendingDTC, confirmedDTC, testNotCompletedSinceLastClear, testFailedSinceLastClear, testNotCompletedThisOperationCycle, warningIndicatorRequested (bit 7). `decode_dtc_status` returns a frozen dataclass with one bool per bit. `parse_read_dtc_by_status_mask` handles the positive response to service 0x19 sub-function 0x02: `59 02 <availabilityMask>` then repeated 4-byte records, a 3-byte DTC and a status byte. `format_dtc` turns the 16-bit fault code into the familiar `P0123`: top 2 bits choose P/C/B/U, the next 2 are the first digit, the last 12 bits are three hex digits. The third DTC byte is the failure type and stays in the record.

**Edge cases.**
- Pending is not confirmed. A fault seen once is pending; it becomes confirmed after it repeats across operation cycles. Alerting on confirmed avoids paging on a one-off glitch, the same debounce idea as persistence in section 3.
- testFailed is the live state; confirmedDTC can stay set after the fault went away until the codes are cleared. "Confirmed and not failed now" means intermittent or healed.
- A response whose length is not 3 plus a multiple of 4 raises. A partial record would otherwise decode as a wrong code.
- The availability mask says which status bits the ECU supports at all; a zero in a flag you did not ask about is not evidence of anything.
- The same 16-bit code means different things for different manufacturers outside the standard OBD range, so key fault histories on (ECU, DTC).

**At scale.** Poll sparingly: ECUs are slow and the diagnostic bus is shared. Store the status byte with a timestamp and diff it, rather than re-alerting on the same confirmed code every poll.

**In one line.** "Eight flags, not one. Pending versus confirmed versus failed-now is the difference between a glitch, a real fault, and one that already went away."

---

## 12. ISO-TP

`IsoTpReassembler`, `build_flow_control`, `segment` in `isotp.py`

**Problem.** A classic CAN frame carries 8 bytes, but a diagnostic response can be kilobytes. ISO-TP splits a message across frames and puts it back together.

**Approach.** The high nibble of the first byte is the frame type. Single frame (0): low nibble is the length 1-7, data follows. First frame (1): 12-bit total length in the low nibble plus the next byte, then 6 data bytes. Consecutive frame (2): low nibble is a sequence number starting at 1 and wrapping 15 to 0, then up to 7 data bytes. Flow control (3): the receiver's reply to a first frame, carrying clear-to-send / wait / overflow, a block size and a minimum gap (STmin). `IsoTpReassembler.feed(frame, ts)` returns the payload when it completes and `None` otherwise. `segment` is the sender side, used for round-trip tests.

**Why flow control exists.** The sender can produce frames faster than a small ECU can consume them, and CAN has no backpressure of its own. The receiver's flow control frame says how many frames to send before pausing (block size) and how fast (STmin). It is the same idea as section 7: the bound has to live where the slow side is.

**Edge cases.**
- Protocol errors are recorded in `errors`, not raised. One damaged frame on a noisy bus must not stop the stream. Wrong sequence number aborts the message; a consecutive frame with no first frame is ignored and counted; a new SF or FF while reassembling aborts the old message and starts the new one (the sender gave up on the old one); a gap longer than N_Cr (default 1 s) between frames aborts it.
- The timeout is checked on the next frame that arrives, using event timestamps passed in. There is no timer thread, so behaviour is deterministic and testable. A real stack would also run a timer so a stalled transfer is reported without waiting for traffic.
- The last frame is padded, so the length in the first frame, not the frame size, decides where the data ends.
- Sequence numbers wrap after 15 consecutive frames; a message of 112 bytes or more is the first to reach the wrap, which is why a test uses 200 bytes.
- Flow control frames are ignored by the receiving side of this class; they belong to the sender's state machine, which is not implemented.

**What changes for CAN FD.** Frames carry up to 64 bytes. A single frame longer than 7 bytes uses an escape: the length nibble is 0 and the next byte holds the real length. Likewise a first frame whose 12-bit length is 0 is followed by a 32-bit length, allowing messages over 4095 bytes. Consecutive frames just hold more data per frame. This code does not implement these; a first frame with length 0 is reported as a bad frame.

**At scale.** A gateway reassembles many conversations at once, so state is keyed by (source, target) address pair, with a cap on buffer memory so a bogus first frame announcing 4095 bytes cannot be used to exhaust it.

**In one line.** "Segmentation is simple. The interesting parts are what you do with a half-finished message when the next frame is wrong, late, or a new message, and how the receiver slows the sender down."

---

## 13. UDS

`parse_uds_response`, `compute_key`, `SecurityAccessServer` in `uds.py`

**Problem.** UDS is the request/response protocol diagnostic tools use to talk to ECUs. A client has to tell success from failure, tell "failed" from "still working", and unlock protected services without the unlock being replayable.

**Approach.** A positive response starts with the request SID plus 0x40 (`0x22` is answered by `0x62`). A negative response is always `7F <request SID> <NRC>`. `parse_uds_response` returns one dataclass for both, with an NRC name table for the common codes (0x10 generalReject, 0x11 serviceNotSupported, 0x12 subFunctionNotSupported, 0x13 incorrectMessageLength, 0x22 conditionsNotCorrect, 0x31 requestOutOfRange, 0x33 securityAccessDenied, 0x35 invalidKey, 0x36 exceededNumberOfAttempts, 0x37 requiredTimeDelayNotExpired, 0x78 responsePending). SecurityAccess (0x27) is a challenge/response: the client asks for a seed, the ECU returns a random one, the client sends back a key computed from the seed and a shared secret, and the ECU compares it with its own computation.

**Edge cases.**
- NRC 0x78 is not an error. It means the ECU received the request and needs more time (erasing flash, for example), and the real response will follow. The client keeps waiting with an extended timeout; `keep_waiting` is true and `is_failure` is false. Treating it as failure makes a tool give up on a slow but healthy ECU.
- The seed is single-use and is consumed by the first key attempt, right or wrong, so a recorded key does not unlock anything later and an attacker cannot try many keys against one seed.
- Three failed keys give NRC 0x36 and start a lockout; attempts during the delay get 0x37, even with a correct key. After the delay the counter restarts. This turns a 2^32 key search into a rate-limited one.
- A key with no outstanding seed returns 0x24 requestSequenceError.
- Key comparison uses `hmac.compare_digest` so timing does not leak how many leading bytes matched.
- `compute_key` is HMAC-SHA256 truncated to 4 bytes. Real ECUs use OEM-specific algorithms, which are often much weaker. A 4-byte key is only acceptable because the lockout limits guesses.
- Simplifications: a single attempt counter for all levels, and `request_seed` is not blocked during a lockout.

**At scale.** The secret must not be the same on every vehicle; production setups derive a per-ECU key from a master key held in a backend HSM, so extracting one ECU's secret does not unlock the fleet. Seed/key proves the tool knows a secret at one moment; it does not authenticate the messages that follow (that is section 14).

**In one line.** "A seed is a one-time challenge: unpredictable, consumed by the first answer, with a lockout so guessing is slow. And 0x78 means wait, not fail."

---

## 14. SecOC

`SecOcSender`, `SecOcReceiver` in `secoc.py`

**Problem.** CAN has no sender identity and no protection against someone injecting or replaying frames. A CRC (section 8) only catches accidents. The receiver needs proof that the sender holds a key and that the frame is new, within a payload that has only a few spare bytes.

**Approach.** The sender appends a truncated freshness value (the low `fv_bits` of a monotonic counter) and a truncated MAC. The MAC covers `data_id || payload || full 64-bit freshness`. The full counter never goes on the wire, so it costs no bandwidth, but it is inside the MAC so every frame has a different tag. The receiver rebuilds the full counter: take its latest accepted value, replace the low bits with the received ones, and if that is not above the latest, add `2^fv_bits` (the low bits wrapped). It checks the result is within the acceptance window, verifies the MAC with `hmac.compare_digest`, and only then advances `latest`.

**Edge cases.**
- A tampered frame must not move the counter. If a forged frame could advance `latest`, an attacker could send one bad frame with a high counter and lock out every genuine frame behind it. Advancing happens last, after the MAC passes.
- Replay vs wrap look the same in the low bits: freshness 4 could be a replay of an old frame or a new frame after a wrap. The receiver checks whether the frame is authentic for the current or previous epoch (REPLAY); otherwise it assumes a wrap. Replays older than one epoch end up as OUT_OF_WINDOW. They are still rejected, only the label is less precise. The cost is one extra MAC computation per frame.
- Lost frames are expected on a bus, so the window allows a gap of up to `acceptance_window` missing frames. A wider window tolerates more loss and gives a replaying attacker more slack; it must be well below `2^fv_bits` or the wrap logic becomes ambiguous.
- Beyond the window the receiver cannot tell loss from attack, so it refuses everything (OUT_OF_WINDOW) until `resync`. The resync message carries the full counter with its own authentication tag (with a different prefix, so it can never double as a data-frame MAC) and only moves the counter forward, so a recorded old resync cannot roll it back.
- `data_id` in the MAC means a valid frame of one message cannot be replayed as another message with the same key.
- A short MAC is a trade: with 24 bits a forger succeeds 1 time in 16 million attempts, so it works only if failed verifications are counted and acted on.
- HMAC-SHA256 stands in for CMAC-AES-128 because the standard library has no AES. Keys are per message group and provisioned securely; a counter reset on reboot must be avoided (persist it or derive freshness from a synchronized master).

**At scale.** Every receiver needs key management for every authenticated message group, plus a freshness manager. Those are the real operational cost of SecOC, not the cryptography. Failed verifications are also a signal: a burst of MAC_FAIL on one ID is an intrusion indicator worth reporting to the fleet.

**In one line.** "A CRC says the bits survived. A MAC with a counter says the right key signed it and that it's new, and the counter only moves after the MAC checks out."

---

## 15. Firmware update

`sign_manifest`, `verify_update` in `firmware.py`

**Problem.** An ECU should only run firmware its manufacturer built, and an attacker (or a bad rollout) should not be able to put it back on a version with a known vulnerability.

**Approach.** An update is an image plus a manifest (version, SHA-256 of the image, signature). `verify_update` returns an enum naming the first failing check: bad signature, bad manifest, rollback, not newer, hash mismatch, or OK. The signature is an HMAC over the canonical JSON of the manifest (sorted keys, no whitespace, so both sides hash the same bytes). It is a stand-in: a real device holds only a public key and verifies an asymmetric signature (ECDSA, Ed25519), so a device compromise does not hand out the ability to sign updates. HMAC needs the same secret on both sides.

**Edge cases.**
- Order matters. The signature is verified first, because until it passes the version and hash in the manifest are just attacker-supplied text. Checking the version before the signature would let an unsigned manifest decide what happens next. After that: field types, then the cheap integer checks, and the SHA-256 of the whole image last, since hashing megabytes is the expensive step and does nothing useful if the manifest is already unacceptable.
- The manifest signs the image hash, not the image. One short signature covers an image of any size, and the hash check binds the two. Both are needed: a valid signature with a different image fails on the hash, and a valid image with an edited manifest fails on the signature.
- Anti-rollback: `rollback_floor` models a monotonic counter in fuses or OTP memory, raised after each update. Version below the floor is refused even with a perfect signature, because old signed firmware is exactly what an attacker wants to reinstall. Counters that only go up are the point; software flags can be reset.
- Signed but malformed manifests (missing version, a string where an int goes, a bool) are BAD_MANIFEST. Python treats `True` as an int, so booleans are excluded explicitly.
- Version equal to the installed one is NOT_NEWER here. A recovery tool that reflashes the same version would need a separate, explicit path.
- Comparisons use `hmac.compare_digest`, which does not matter for a public hash but keeps one habit for everything secret.

**Chain of trust.** Secure boot starts with an immutable boot ROM that holds a root public key (or its hash, in fuses). The ROM verifies the first-stage bootloader's signature before running it; that bootloader verifies the next stage, and so on up to the application. Each link is verified by the one before it, so trust flows from the one thing that cannot be modified. An update process is the same check repeated at install time: the new image is accepted only if a boot-time check would accept it, so a device can never be updated into a state it would refuse to boot.

**At scale.** Updates are staged: install into the inactive bank, verify, switch, and fall back if the new image fails to boot. Signing keys live in an HSM, with a separate key per stage so a leak is contained, and a revocation path for compromised keys that goes through the same monotonic counters.

**In one line.** "Verify the signature before trusting any field of what it signs, and refuse old signed versions, because 'authentic' and 'current' are separate questions."

---

## 16. DBC as the single source of truth

`parse_dbc` and `decode_message` in `dbc.py`; `scripts/dbc_codegen.py` and `sil/messages.dbc`

**Problem.** The C++ simulator packs CAN frames and the Python checker decodes them. If each side hand-writes bit positions, they will drift apart, and the failure looks like a sensor bug rather than a tooling bug.

**Approach.** One file, `sil/messages.dbc`, describes every signal. `parse_dbc` reads the `BO_`, `SG_` and `VAL_` lines. `decode_message` then calls the existing `decode_can_signal` for each signal, so there is still exactly one Python implementation of Intel and Motorola bit extraction. The code generator imports the same parser and writes `sil/include/sil/generated/messages.hpp`: constexpr IDs and `pack`/`unpack` per message. A table of golden vectors (`sil/testdata/dbc_golden.txt`, bytes produced by a separate bit-string packer) is read by both sides: the C++ test packs the values and compares bytes, the Python test decodes the bytes and compares values. A `VAL_` value table becomes an `enum class` (the harness event codes are one), with labels that must be valid, unique identifiers that fit the signal. A test regenerates the header in memory and fails if the committed copy differs.

**Edge cases.**
- Out of range on pack: saturate to the raw range of the bit width, NaN packs as raw 0, ties round away from zero. The DBC `[min|max]` is documentation and is not enforced, so a sensor glitch shows up as a pinned value rather than wrapping silently.
- Signals with scale 1 and offset 0 are exact integers on both sides. A 64-bit nanosecond timestamp would lose its low bits in a double, so these never go through floating point.
- The generator refuses overlapping signals, signals that do not fit the DLC, and scaled signals wider than 52 bits.
- Multiplexed signals and extended-ID flags are not modelled; the parser rejects the former and strips bit 31 for the latter.
- UDS (0x7E0/0x7E8) is an ISO-TP byte stream, not a set of signals, so it is not in the DBC.

**At scale.** Real programs have many DBCs, one per bus and per vehicle variant, with version control on the file and a build step that fails when the generated code is stale (as the test does here). Production DBC tools also handle multiplexing and attributes; this parser reads the minimum the harness needs (messages, signals, value tables).

**In one line.** "Describe each signal once, generate the encoder, reuse the decoder, and let a shared table of bytes prove both sides agree."

---

## What I'd build next

1. Hysteresis in limits and time-based persistence.
2. DBC value tables and multiplexed signals (the minimal parser in section 16 skips both).
3. A FastAPI service exposing `/fleet/summary` and `/units/{id}/health` from the SQLite store.
4. Replace the in-memory pipeline with a consumer reading from a real socket, so `split_packets` handles real partial reads.
5. Feed `BusMonitor` and DTC status into the event pipeline so vehicle faults flow through `summarize_events` like telemetry limits do.
6. ISO-TP sender state machine (obeying flow control) and the CAN FD escape formats.
7. Asymmetric signatures for firmware manifests, and CMAC-AES for SecOC, once a crypto dependency is acceptable.

---

## Known gaps / next work

Found while drawing the system in `docs/architecture.html`. None of these are implemented.

- **The bridge.** Nothing converts CAN data to CCSDS packets. The simulator makes CCSDS directly, so the vehicle-network modules never feed the fleet pipeline. The telematics unit on the architecture page is concept only.
- **Packet loss on the bus.** A dropped CAN frame shows up only as a `BusMonitor` timeout for periodic IDs. Nothing turns that into an `Event`.
- **Bus-off.** `FaultConfinement` reaching bus-off, and the resulting `BusMonitor` timeouts, are not reported to the fleet pipeline.
- **Replay attack.** `SecOcReceiver.verify` rejects a replay (REPLAY or OUT_OF_WINDOW), but the rejection is not reported to the fleet.
- **Stuck sensor.** A value frozen inside its limits is invisible to the fleet `limits` stage, which only compares values with thresholds. A stuck-value check exists only as a planned ECU fault monitor.
- **DTCs.** Confirmed fault codes read over UDS 0x19 (`parse_read_dtc_by_status_mask`, `decode_dtc_status`) are not ingested by the fleet pipeline.
- **ECU side.** The valve controller's control task, fault monitors, DTC manager, 0x19 server and NVM are planned in the C++ SIL harness (`sil` branch); only the algorithm models above exist in Python.
- **Live silence check.** `find_stale_sources` is not called by `run_pipeline`; the pipeline only uses the historical `find_silences`.
