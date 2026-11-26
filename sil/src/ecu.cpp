#include "sil/ecu.hpp"

#include <cmath>

#include "sil/ecu_params.hpp"
#include "sil/generated/messages.hpp"

namespace sil {

namespace {
PidConfig pid_config() {
  PidConfig c;
  c.kp = ecu_params::kKp;
  c.ki = ecu_params::kKi;
  c.kd = ecu_params::kKd;
  c.tau_d_s = ecu_params::kDerivativeFilterS;
  c.out_min = 0.0;
  c.out_max = 100.0;
  c.dt_s = 0.001;
  return c;
}
}  // namespace

Ecu::Ecu(Bus& bus, EcuConfig config)
    : bus_(bus),
      config_(config),
      pid_(pid_config()),
      dtcs_{Dtc(ecu_params::kDtcSensorRange, ecu_params::kConfirmRuns),
            Dtc(ecu_params::kDtcSensorStuck, ecu_params::kConfirmRuns),
            Dtc(ecu_params::kDtcSetpointNotReached, ecu_params::kConfirmRuns)},
      uds_([this] { return dtc_records(); }, dtc_bit::kSupportedMask),
      isotp_(IsoTpEndpoint::Config{kUdsResponseId, kUdsRequestId},
             [this](const CanFrame& f, Nanos now) { bus_.transmit(node_, f, now); },
             [this](std::span<const std::uint8_t> m, Nanos now) { on_request(m, now); }) {
  node_ = bus_.attach("ecu", [this](const CanFrame& f, Nanos when) {
    if (f.id == dbc::PlantSensor::kId) {
      if (const auto m = dbc::PlantSensor::unpack(f.payload())) on_sample(m->fluid_temp, m->sensor_seq);
    } else if (f.id == kUdsRequestId) {
      isotp_.on_frame(f, when);
    } else if (aux_) {
      aux_(f, when);
    }
  });
}

std::vector<DtcRecord> Ecu::dtc_records() const {
  std::vector<DtcRecord> out;
  for (const Dtc& d : dtcs_) out.push_back(DtcRecord{d.code(), d.status()});
  return out;
}

void Ecu::on_request(std::span<const std::uint8_t> request, Nanos now) {
  ++diag_requests_;
  const auto response = uds_.handle(request);
  isotp_.abort_send();  // the tester moved on; drop any response still in progress
  isotp_.send(response, now);
}

void Ecu::on_sample(double temp_c, std::uint64_t seq) {
  ++samples_;
  same_run_ = (have_sample_ && temp_c == measured_c_) ? same_run_ + 1 : 1;
  if (temp_c < ecu_params::kSensorMinC || temp_c > ecu_params::kSensorMaxC) range_violation_ = true;
  have_sample_ = true;
  fresh_ = true;
  measured_c_ = temp_c;
  last_seq_ = seq;
}

void Ecu::control_step(Nanos now) {
  isotp_.tick(now);
  if (have_sample_ && fresh_) {
    valve_cmd_pct_ = pid_.update(config_.setpoint_c, measured_c_);
    fresh_ = false;
  }
  dbc::ValveCmd m;
  m.valve_cmd = valve_cmd_pct_;
  m.cmd_alive = cmd_alive_++ & 0xF;
  bus_.transmit(node_, make_frame(dbc::ValveCmd::kId, m.pack()), now);
}

std::uint64_t Ecu::fault_flags() const {
  std::uint64_t f = 0;
  if (dtcs_[kRange].failing()) f |= fault_flag::kRangeFailing;
  if (dtcs_[kStuck].failing()) f |= fault_flag::kStuckFailing;
  if (dtcs_[kSetpoint].failing()) f |= fault_flag::kSetpointFailing;
  if (dtcs_[kRange].confirmed()) f |= fault_flag::kRangeConfirmed;
  if (dtcs_[kStuck].confirmed()) f |= fault_flag::kStuckConfirmed;
  if (dtcs_[kSetpoint].confirmed()) f |= fault_flag::kSetpointConfirmed;
  return f;
}

void Ecu::monitor_step(Nanos now) {
  constexpr std::uint64_t kLimitRuns =
      static_cast<std::uint64_t>(ecu_params::kSetpointTimeLimitS / 0.01 + 0.5);

  dtcs_[kRange].report(range_violation_);
  range_violation_ = false;

  dtcs_[kStuck].report(same_run_ >= ecu_params::kStuckSamples);

  if (have_sample_ && std::fabs(measured_c_ - config_.setpoint_c) > ecu_params::kSetpointBandC) {
    ++out_of_band_runs_;
  } else {
    out_of_band_runs_ = 0;
  }
  dtcs_[kSetpoint].report(out_of_band_runs_ >= kLimitRuns);

  dbc::EcuTelemetry t;
  t.fluid_temp = measured_c_;
  t.setpoint = config_.setpoint_c;
  t.valve_pos = valve_cmd_pct_;
  t.counter = tel_counter_++ & 0xF;
  t.fault_flags = fault_flags();
  bus_.transmit(node_, make_frame(dbc::EcuTelemetry::kId, t.pack()), now);
}

}  // namespace sil
