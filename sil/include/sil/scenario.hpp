#pragma once
// Scenario description: what a run injects and with which parameters.
//
//   [scenario]            seed, duration_s
//   [ecu]                 setpoint_c
//   [diag]                poll_period_ms     tester poll period (default 20)
//   [clock]               drift_ppm, offset_ns   ECU oscillator error and initial offset
//   [sync]                period_ms (default 100; 0 disables), servo_gain (0..1, default 1)
//   [fault.sensor_stuck]  start_s, end_s
//   [fault.bus_off]       node (ecu|plant), start_s, end_s
//   [fault.frame_loss]    ids (comma list, 0x080 style), prob, burst, start_s, end_s
//   [fault.latency_spike] task, extra_us, every, start_s, end_s
// A fault section's presence enables it. end_s omitted (or negative) means "until the
// end of the run". Unknown sections and keys are errors so typos cannot go unnoticed.

#include <cstdint>
#include <string>
#include <vector>

namespace sil {

struct FaultWindow {
  bool enabled = false;
  double start_s = 0.0;
  double end_s = -1.0;  // < 0: until the end
  bool active_at(double t_s) const { return enabled && t_s >= start_s && (end_s < 0 || t_s < end_s); }
};

struct ScenarioConfig {
  std::string name = "unnamed";
  std::uint64_t seed = 1;
  double duration_s = 60.0;
  double setpoint_c = 50.0;
  double poll_period_ms = 20.0;
  double clock_drift_ppm = 0.0;
  std::int64_t clock_offset_ns = 0;
  double sync_period_ms = 100.0;
  double sync_servo_gain = 1.0;

  FaultWindow sensor_stuck;

  struct BusOff : FaultWindow {
    std::string node = "ecu";
  } bus_off;

  struct FrameLoss : FaultWindow {
    std::vector<std::uint32_t> ids;
    double prob = 0.0;
    unsigned burst = 1;  // frames dropped per trigger (1 = independent drops)
  } frame_loss;

  struct LatencySpike : FaultWindow {
    std::string task = "ecu_1k";
    double extra_us = 0.0;
    unsigned every = 1;  // every Nth job of the task
  } latency_spike;
};

ScenarioConfig parse_scenario(const std::string& ini_text, const std::string& name);
// The effective parameters as a JSON object (for run.json).
std::string scenario_to_json(const ScenarioConfig& c);
std::string json_escape(const std::string& s);

}  // namespace sil
