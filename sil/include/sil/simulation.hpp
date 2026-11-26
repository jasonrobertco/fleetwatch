#pragma once
// Wires one scenario together: clock, scheduler, bus, plant, ECU, tester, harness and
// fault injection, with a candump logger on the bus.
//
// Tasks (one simulated core, non-preemptive, fixed priority = registration order)
//   harness     1 kHz  phase 0      fault timeline, ground-truth events
//   plant_1k    1 kHz  phase 0      physics + PLANT_SENSOR
//   ecu_1k      1 kHz  phase 300us  PID + VALVE_CMD            (ECU oscillator time)
//   ecu_100hz   100 Hz phase 2.3ms  monitors + ECU_TELEMETRY   (ECU oscillator time)
//   tester      poll_period, phase 1ms
//   ptp_master  sync period, phase 5ms  (true-time master on the harness node)
// Modeled job costs (deterministic mode only; assumed, not measured) are in simulation.cpp.
// Every node shares the one simulated core, so a latency spike injected into an ECU
// task also delays the tasks released after it. That is a simplification.
//
// Time: models see "simulation time" = clock - clock at construction. In deterministic
// mode the scheduler advance hook polls the bus before simulated time moves, so bus
// events and task releases interleave in exact time order. In realtime mode each task
// polls the bus when it starts.
//
// Harness events: faults start and stop inside the 1 kHz harness task, so injection
// times have 1 ms resolution. Each start/stop is sent as a HARNESS_EVENT frame at that
// moment; the frame is logged when the bus delivers it (a few hundred microseconds
// later at most, behind higher-priority traffic). HARNESS_EVENT frames are exempt from
// the frame-loss fault.

#include <cstdint>
#include <iosfwd>
#include <memory>
#include <string>
#include <vector>

#include "sil/candump_logger.hpp"
#include "sil/clock.hpp"
#include "sil/ecu.hpp"
#include "sil/ecu_clock.hpp"
#include "sil/generated/messages.hpp"
#include "sil/in_process_bus.hpp"
#include "sil/plant.hpp"
#include "sil/rng.hpp"
#include "sil/scenario.hpp"
#include "sil/scheduler.hpp"
#include "sil/tester.hpp"
#include "sil/time_sync.hpp"

namespace sil {

enum class RunMode { Deterministic, Realtime };

struct TaskReport {
  std::string name;
  Nanos period_ns;
  std::uint64_t runs;
  std::uint64_t deadline_misses;
  JitterStats start_jitter;
};

struct RunReport {
  std::vector<TaskReport> tasks;
  std::uint64_t frames_logged = 0;
  std::uint64_t frames_dropped_by_fault = 0;
  std::uint64_t trace_hash = 0;
  TesterCounters tester;
  PtpCounters ptp_master;
  PtpCounters ptp_slave;
  std::uint64_t ecu_diag_requests = 0;
};

class Simulation {
 public:
  Simulation(ScenarioConfig config, RunMode mode, std::ostream& candump_out);

  void run();  // the scenario's duration_s
  RunReport report() const;
  const ScenarioConfig& config() const { return cfg_; }
  RunMode mode() const { return mode_; }

  // Inspection for tests.
  Plant& plant() { return *plant_; }
  Ecu& ecu() { return *ecu_; }
  Tester& tester() { return *tester_; }
  InProcessBus& bus() { return bus_; }
  const EcuClock& ecu_clock() const { return ecu_clock_; }
  const PtpMaster& ptp_master() const { return *ptp_master_; }
  const PtpSlave& ptp_slave() const { return *ptp_slave_; }

 private:
  Nanos sim_now(Nanos clock_time) const { return clock_time - t0_; }
  Nanos enter(const JobContext& ctx);  // bus poll + sim time at job start
  void harness_step(Nanos now);
  void log_event(dbc::HarnessEventEventCode code, std::int64_t arg, Nanos now);
  FrameFault on_frame_attempt(NodeId sender, const CanFrame& f, Nanos tx_start);

  ScenarioConfig cfg_;
  RunMode mode_;
  std::unique_ptr<Clock> clock_;
  Nanos t0_ = 0;
  Scheduler sched_;
  InProcessBus bus_;
  CandumpLogger logger_;
  std::uint64_t frames_logged_ = 0;
  std::uint64_t frames_dropped_ = 0;

  EcuClock ecu_clock_;
  std::unique_ptr<Plant> plant_;
  std::unique_ptr<Ecu> ecu_;
  std::unique_ptr<Tester> tester_;
  NodeId harness_node_ = 0;
  std::unique_ptr<PtpMaster> ptp_master_;
  std::unique_ptr<PtpSlave> ptp_slave_;
  std::vector<std::string> task_names_;
  std::vector<Nanos> task_periods_;

  // Fault state.
  Rng loss_rng_;
  bool started_ = false;
  bool stuck_active_ = false;
  bool bus_off_active_ = false;
  bool loss_active_ = false;
  bool spike_active_ = false;
  TaskId spike_task_ = 0;
  std::vector<std::pair<std::uint32_t, unsigned>> burst_left_;
};

void write_run_json(std::ostream& out, const ScenarioConfig& cfg, RunMode mode, const RunReport& report);

}  // namespace sil
