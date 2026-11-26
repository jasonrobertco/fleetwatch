#pragma once
// PTP-style two-way time exchange over CAN (PTP_SYNC / PTP_DELAY_REQ / PTP_DELAY_RESP).
//
//   master (true time)              slave (ECU clock)
//   t1 = SYNC transmit call  ---->  t2 = ECU clock at SYNC delivery
//   t4 = true time at delivery <--  t3 = ECU clock at DELAY_REQ transmit call
//   DELAY_RESP carries t4  ------>  offset = ((t2 - t1) - (t4 - t3)) / 2   (ECU minus master)
//
// Every message of one exchange carries the same 8-bit sequence number. The slave keeps
// one pending exchange and uses a DELAY_RESP only if its number matches; a newer SYNC
// replaces a pending exchange whose response never came. A lost SYNC, DELAY_REQ or
// DELAY_RESP therefore costs one estimate and can never pair timestamps of different
// exchanges. (Phase A matched them by arrival order, which a lost frame would break.)
//
// Servo: after each estimate the slave steps its software time by -gain * estimate
// (gain 1 = full step). It does not steer frequency, so between exchanges the error
// grows by drift * period. The software timestamps (t1, t3 are taken when the frame is
// queued, not when it hits the wire) make queueing delay the main error source: the
// formula assumes the path delays are equal, and arbitration makes them differ.
// Timestamps are 56-bit signed nanoseconds on the wire.

#include <cstdint>
#include <functional>

#include "sil/bus.hpp"
#include "sil/ecu_clock.hpp"

namespace sil {

struct PtpCounters {
  std::uint64_t syncs_sent = 0;
  std::uint64_t delay_reqs_sent = 0;   // slave
  std::uint64_t delay_resps_sent = 0;  // master
  std::uint64_t estimates = 0;
  std::uint64_t stale_responses_ignored = 0;
  std::uint64_t exchanges_abandoned = 0;  // a new SYNC arrived before the response
};

class PtpMaster {
 public:
  PtpMaster(Bus& bus, NodeId node) : bus_(bus), node_(node) {}
  void send_sync(Nanos now);                        // t1 = now
  void on_frame(const CanFrame& f, Nanos when);     // DELAY_REQ -> DELAY_RESP
  const PtpCounters& counters() const { return c_; }

 private:
  Bus& bus_;
  NodeId node_;
  std::uint8_t seq_ = 0;
  PtpCounters c_;
};

class PtpSlave {
 public:
  // (when, estimate_ns, true_offset_before_correction_ns); called before the clock is corrected.
  using EstimateFn = std::function<void(Nanos when, Nanos estimate, Nanos true_offset)>;

  PtpSlave(Bus& bus, NodeId node, EcuClock& clock, int servo_gain_permille, EstimateFn on_estimate)
      : bus_(bus), node_(node), clock_(clock), gain_permille_(servo_gain_permille), on_estimate_(std::move(on_estimate)) {}

  void on_frame(const CanFrame& f, Nanos when);
  const PtpCounters& counters() const { return c_; }

 private:
  Bus& bus_;
  NodeId node_;
  EcuClock& clock_;
  int gain_permille_;
  EstimateFn on_estimate_;
  bool pending_ = false;
  std::uint8_t seq_ = 0;
  Nanos t1_ = 0, t2_ = 0, t3_ = 0;
  PtpCounters c_;
};

}  // namespace sil
