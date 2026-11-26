#include "sil/simulation.hpp"

#include <algorithm>
#include <cmath>
#include <ostream>
#include <stdexcept>

namespace sil {

namespace {
constexpr Nanos kUs = 1'000;
constexpr Nanos kMs = 1'000'000;

// Modeled CPU cost per job in deterministic mode. ASSUMED figures for a small MCU, chosen
// before running anything; they set the shape of the schedule, not a measurement.
constexpr Nanos kCostHarness = 5 * kUs;
constexpr Nanos kCostPlant = 30 * kUs;
constexpr Nanos kCostEcuFast = 120 * kUs;
constexpr Nanos kCostEcuTelemetry = 200 * kUs;
constexpr Nanos kCostTester = 20 * kUs;
constexpr Nanos kCostPtp = 20 * kUs;

constexpr std::uint64_t kStreamLoss = 2;

Nanos to_ns(double seconds) { return static_cast<Nanos>(std::llround(seconds * 1e9)); }
}  // namespace

Simulation::Simulation(ScenarioConfig config, RunMode mode, std::ostream& candump_out)
    : cfg_(std::move(config)),
      mode_(mode),
      clock_(mode == RunMode::Deterministic ? std::unique_ptr<Clock>(std::make_unique<SimClock>())
                                            : std::unique_ptr<Clock>(std::make_unique<MonotonicClock>())),
      t0_(clock_->now_ns()),
      sched_(*clock_),
      logger_("vcan0", candump_out),
      ecu_clock_(static_cast<std::int64_t>(std::llround(cfg_.clock_drift_ppm * 1000.0)), cfg_.clock_offset_ns),
      loss_rng_(derive_seed(cfg_.seed, kStreamLoss)) {
  bus_.add_tap([this](const CanFrame& f, Nanos t) {
    ++frames_logged_;
    logger_.log(f, t);
  });
  plant_ = std::make_unique<Plant>(bus_, PlantParams{}, cfg_.seed);
  ecu_ = std::make_unique<Ecu>(bus_, EcuConfig{cfg_.setpoint_c});
  tester_ = std::make_unique<Tester>(bus_);
  harness_node_ = bus_.attach("harness", [this](const CanFrame& f, Nanos when) {
    if (ptp_master_) ptp_master_->on_frame(f, when);
  });
  ptp_master_ = std::make_unique<PtpMaster>(bus_, harness_node_);
  ptp_slave_ = std::make_unique<PtpSlave>(
      bus_, ecu_->node(), ecu_clock_, static_cast<int>(std::llround(cfg_.sync_servo_gain * 1000.0)),
      [this](Nanos when, Nanos estimate, Nanos true_offset) {
        // Ground truth for the estimation error: the estimate and the true offset at the same instant.
        log_event(dbc::HarnessEventEventCode::SyncEstimate, estimate, when);
        log_event(dbc::HarnessEventEventCode::TrueClockOffsetAtEstimate, true_offset, when);
      });
  ecu_->set_aux_handler([this](const CanFrame& f, Nanos when) { ptp_slave_->on_frame(f, when); });

  bus_.set_fault_hook([this](NodeId s, const CanFrame& f, Nanos t) { return on_frame_attempt(s, f, t); });

  const auto add = [this](const std::string& name, Nanos period, Nanos phase, Nanos cost,
                          std::function<void(Nanos)> body) {
    task_names_.push_back(name);
    task_periods_.push_back(period);
    sched_.add_task(TaskSpec{name, period, phase, cost, [this, body = std::move(body)](const JobContext& ctx) {
                               body(enter(ctx));
                             }});
  };
  add("harness", kMs, 0, kCostHarness, [this](Nanos now) { harness_step(now); });
  add("plant_1k", kMs, 0, kCostPlant, [this](Nanos now) { plant_->step(now); });
  // ECU tasks run on the ECU oscillator: their periods and phases are stretched by its drift.
  add("ecu_1k", ecu_clock_.scale_period(kMs), ecu_clock_.scale_period(300 * kUs), kCostEcuFast,
      [this](Nanos now) { ecu_->control_step(now); });
  add("ecu_100hz", ecu_clock_.scale_period(10 * kMs), ecu_clock_.scale_period(2300 * kUs), kCostEcuTelemetry,
      [this](Nanos now) { ecu_->monitor_step(now); });
  add("tester", to_ns(cfg_.poll_period_ms / 1000.0), kMs, kCostTester, [this](Nanos now) { tester_->poll(now); });

  if (cfg_.sync_period_ms > 0) {
    add("ptp_master", to_ns(cfg_.sync_period_ms / 1000.0), 5 * kMs, kCostPtp, [this](Nanos now) {
      log_event(dbc::HarnessEventEventCode::TrueClockOffset, ecu_clock_.true_offset(now), now);
      ptp_master_->send_sync(now);
    });
  }

  if (cfg_.latency_spike.enabled) {
    const auto it = std::find(task_names_.begin(), task_names_.end(), cfg_.latency_spike.task);
    if (it == task_names_.end()) throw std::runtime_error("latency_spike: unknown task '" + cfg_.latency_spike.task + "'");
    spike_task_ = static_cast<TaskId>(it - task_names_.begin());
  }
  sched_.set_cost_hook([this](TaskId task, std::uint64_t run, Nanos) -> Nanos {
    if (spike_active_ && task == spike_task_ && run % cfg_.latency_spike.every == 0) {
      return to_ns(cfg_.latency_spike.extra_us / 1e6);
    }
    return 0;
  });
  sched_.set_advance_hook([this](Nanos t) { bus_.poll(sim_now(t)); });
  if (cfg_.bus_off.enabled && cfg_.bus_off.node != "ecu" && cfg_.bus_off.node != "plant") {
    throw std::runtime_error("bus_off: unknown node");
  }
}

Nanos Simulation::enter(const JobContext& ctx) {
  const Nanos now = sim_now(ctx.start);
  bus_.poll(now);
  return now;
}

void Simulation::log_event(dbc::HarnessEventEventCode code, std::int64_t arg, Nanos now) {
  dbc::HarnessEvent e;
  e.event_code = static_cast<std::uint64_t>(code);
  e.event_arg = arg;
  bus_.transmit(harness_node_, make_frame(dbc::HarnessEvent::kId, e.pack()), now);
}

FrameFault Simulation::on_frame_attempt(NodeId, const CanFrame& f, Nanos) {
  FrameFault ff;
  if (f.id == dbc::HarnessEvent::kId) return ff;  // ground truth is never lost
  if (!loss_active_ || std::find(cfg_.frame_loss.ids.begin(), cfg_.frame_loss.ids.end(), f.id) == cfg_.frame_loss.ids.end()) {
    return ff;
  }
  auto it = std::find_if(burst_left_.begin(), burst_left_.end(), [&](const auto& b) { return b.first == f.id; });
  if (it == burst_left_.end()) {
    burst_left_.emplace_back(f.id, 0U);
    it = burst_left_.end() - 1;
  }
  if (it->second > 0) {
    --it->second;
    ff.drop = true;
  } else if (loss_rng_.chance(cfg_.frame_loss.prob)) {
    it->second = cfg_.frame_loss.burst - 1;
    ff.drop = true;
  }
  if (ff.drop) ++frames_dropped_;
  return ff;
}

void Simulation::harness_step(Nanos now) {
  using Code = dbc::HarnessEventEventCode;
  if (!started_) {
    started_ = true;
    log_event(Code::ScenarioStart, 0, now);
    if (ecu_clock_.drift_ppb() != 0) log_event(Code::ClockFaultStart, ecu_clock_.drift_ppb(), now);
    if (cfg_.clock_offset_ns != 0) log_event(Code::ClockInitialOffset, cfg_.clock_offset_ns, now);
  }
  const double t_s = static_cast<double>(now) / 1e9;
  const auto edge = [&](const FaultWindow& w, bool& active, Code start, Code end, std::int64_t arg, auto&& apply) {
    const bool want = w.active_at(t_s);
    if (want == active) return;
    active = want;
    apply(want);
    log_event(want ? start : end, arg, now);
  };
  edge(cfg_.sensor_stuck, stuck_active_, Code::SensorStuckStart, Code::SensorStuckEnd, 0,
       [this](bool on) { plant_->set_sensor_stuck(on); });
  const bool plant_node = cfg_.bus_off.node == "plant";
  edge(cfg_.bus_off, bus_off_active_, Code::BusOffStart, Code::BusOffEnd, plant_node ? 0 : 1, [&](bool on) {
    bus_.force_tx_errors(plant_node ? plant_->node() : ecu_->node(), on ? InProcessBus::kForever : 0);
  });
  edge(cfg_.frame_loss, loss_active_, Code::FrameLossStart, Code::FrameLossEnd,
       static_cast<std::int64_t>(std::llround(cfg_.frame_loss.prob * 1e6)), [this](bool on) {
         if (!on) burst_left_.clear();
       });
  edge(cfg_.latency_spike, spike_active_, Code::LatencySpikeStart, Code::LatencySpikeEnd,
       static_cast<std::int64_t>(std::llround(cfg_.latency_spike.extra_us)), [](bool) {});
}

void Simulation::run() {
  sched_.run_for(to_ns(cfg_.duration_s));
  const Nanos end = sim_now(clock_->now_ns());
  log_event(dbc::HarnessEventEventCode::ScenarioEnd, 0, end);
  bus_.poll(end + 5 * kMs);  // let the last frames finish
}

RunReport Simulation::report() const {
  RunReport r;
  for (TaskId i = 0; i < task_names_.size(); ++i) {
    const TaskStats s = sched_.stats(i);
    r.tasks.push_back(TaskReport{task_names_[i], task_periods_[i], s.runs, s.deadline_misses, s.start_jitter});
  }
  r.frames_logged = frames_logged_;
  r.frames_dropped_by_fault = frames_dropped_;
  r.trace_hash = sched_.trace_hash();
  r.tester = tester_->counters();
  r.ptp_master = ptp_master_->counters();
  r.ptp_slave = ptp_slave_->counters();
  r.ecu_diag_requests = ecu_->diag_requests();
  return r;
}

void write_run_json(std::ostream& out, const ScenarioConfig& cfg, RunMode mode, const RunReport& r) {
  out << "{\n  \"schema\": 1,\n";
  out << "  \"name\": \"" << json_escape(cfg.name) << "\",\n";
  out << "  \"mode\": \"" << (mode == RunMode::Deterministic ? "deterministic" : "realtime") << "\",\n";
  out << "  \"seed\": " << cfg.seed << ",\n";
  out << "  \"log_epoch_unix_s\": 1700000000,\n";
  out << "  \"scenario\": " << scenario_to_json(cfg) << ",\n";
  out << "  \"scheduler\": {\n    \"trace_hash\": \"" << std::hex << r.trace_hash << std::dec << "\",\n    \"tasks\": [\n";
  for (std::size_t i = 0; i < r.tasks.size(); ++i) {
    const TaskReport& t = r.tasks[i];
    out << "      {\"name\": \"" << t.name << "\", \"period_ns\": " << t.period_ns << ", \"runs\": " << t.runs
        << ", \"deadline_misses\": " << t.deadline_misses << ", \"start_jitter_ns\": {\"p50\": " << t.start_jitter.p50
        << ", \"p99\": " << t.start_jitter.p99 << ", \"max\": " << t.start_jitter.max << "}}"
        << (i + 1 < r.tasks.size() ? "," : "") << "\n";
  }
  out << "    ]\n  },\n";
  out << "  \"counters\": {\"frames_logged\": " << r.frames_logged << ", \"frames_dropped_by_fault\": "
      << r.frames_dropped_by_fault << ", \"diag_requests_at_ecu\": " << r.ecu_diag_requests
      << ", \"tester_requests\": " << r.tester.requests_sent << ", \"tester_positive\": " << r.tester.positive_responses
      << ", \"tester_negative\": " << r.tester.negative_responses << ", \"tester_missed\": " << r.tester.missed_responses
      << "}\n}\n";
}

}  // namespace sil
