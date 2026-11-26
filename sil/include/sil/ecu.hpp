#pragma once
// The ECU under test: PID valve controller, fault monitors, DTC table, telemetry.
//
//  control_step()  1 kHz task. Reads the latest PLANT_SENSOR sample, runs the PID
//                  and sends VALVE_CMD. If no new sample arrived since the previous
//                  step (a lost frame) the PID is not advanced and the last output
//                  is sent again: hold, never extrapolate.
//  monitor_step()  100 Hz task. Runs the three monitors, updates the DTC statuses
//                  and sends ECU_TELEMETRY.
//  Sample handling happens in the receive handler (like an interrupt), so a late
//  task does not lose or reorder samples.
//
// Monitors (calibration in ecu_params.hpp)
//   sensor out of range : any sample since the last run outside [min, max]
//   sensor stuck        : the latest kStuckSamples fresh samples are identical
//   setpoint not reached: |T - setpoint| > band for kSetpointTimeLimitS, counted in
//                         monitor runs
// With no new samples (bus-off, heavy loss) the monitors keep judging the last good
// sample; there is no separate "sensor missing" monitor.
//
// Diagnostics: ISO-TP on 0x7E0 (request) / 0x7E8 (response) with the UDS services in
// uds_server.hpp. Frames are handled in the receive handler, i.e. at the moment of
// delivery; the 1 kHz task only ticks the ISO-TP timers (STmin, N_Bs, N_Cr). A new
// request abandons a response still being sent.
//
// FaultFlags (ECU_TELEMETRY): bit0/1/2 = range/stuck/setpoint monitor failing now;
// bit8/9/10 = the same DTC confirmed.

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "sil/bus.hpp"
#include "sil/dtc.hpp"
#include "sil/isotp.hpp"
#include "sil/pid.hpp"
#include "sil/uds_server.hpp"

namespace sil {

inline constexpr std::uint32_t kUdsRequestId = 0x7E0;
inline constexpr std::uint32_t kUdsResponseId = 0x7E8;

struct EcuConfig {
  double setpoint_c = 50.0;
};

namespace fault_flag {
inline constexpr std::uint64_t kRangeFailing = 1U << 0;
inline constexpr std::uint64_t kStuckFailing = 1U << 1;
inline constexpr std::uint64_t kSetpointFailing = 1U << 2;
inline constexpr std::uint64_t kRangeConfirmed = 1U << 8;
inline constexpr std::uint64_t kStuckConfirmed = 1U << 9;
inline constexpr std::uint64_t kSetpointConfirmed = 1U << 10;
}  // namespace fault_flag

class Ecu {
 public:
  enum DtcIndex : std::size_t { kRange = 0, kStuck = 1, kSetpoint = 2, kDtcCount = 3 };

  Ecu(Bus& bus, EcuConfig config);

  void control_step(Nanos now);
  void monitor_step(Nanos now);

  NodeId node() const { return node_; }
  // Frames the ECU does not handle itself (time sync) are passed to this hook with their delivery time.
  void set_aux_handler(std::function<void(const CanFrame&, Nanos)> h) { aux_ = std::move(h); }
  const std::array<Dtc, kDtcCount>& dtcs() const { return dtcs_; }
  double setpoint_c() const { return config_.setpoint_c; }
  double measured_c() const { return measured_c_; }
  double valve_cmd_pct() const { return valve_cmd_pct_; }
  std::uint64_t fault_flags() const;
  std::uint64_t samples_received() const { return samples_; }
  const Pid& pid() const { return pid_; }
  const IsoTpEndpoint& isotp() const { return isotp_; }
  std::uint64_t diag_requests() const { return diag_requests_; }

 private:
  void on_sample(double temp_c, std::uint64_t seq);
  void on_request(std::span<const std::uint8_t> request, Nanos now);
  std::vector<DtcRecord> dtc_records() const;

  Bus& bus_;
  EcuConfig config_;
  NodeId node_ = 0;
  Pid pid_;
  std::array<Dtc, kDtcCount> dtcs_;
  UdsServer uds_;
  IsoTpEndpoint isotp_;
  std::uint64_t diag_requests_ = 0;
  std::function<void(const CanFrame&, Nanos)> aux_;

  // Latest sample.
  bool have_sample_ = false;
  bool fresh_ = false;
  double measured_c_ = 0.0;
  std::uint64_t last_seq_ = 0;
  std::uint64_t samples_ = 0;

  // Monitor state.
  bool range_violation_ = false;
  unsigned same_run_ = 0;
  std::uint64_t out_of_band_runs_ = 0;

  // Outputs.
  double valve_cmd_pct_ = 0.0;
  std::uint64_t cmd_alive_ = 0;
  std::uint64_t tel_counter_ = 0;
};

}  // namespace sil
