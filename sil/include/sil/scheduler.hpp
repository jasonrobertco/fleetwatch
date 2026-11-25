#pragma once
// Cyclic executive: fixed-priority, non-preemptive, one task runs at a time.
//
// A task is released at epoch + phase + k * period (absolute, never "last start
// plus period"). Among released tasks the lowest task id (registration order)
// runs first. A job's implicit deadline is its next release: it misses if it
// finishes after release + period. A late job is not skipped; every release
// runs, so an overloaded task builds a backlog and keeps missing.
//
// Deterministic mode (SimClock): a job costs modeled_cost_ns of simulated time
// plus whatever the cost hook adds (Phase B injects latency spikes there).
// Real-time mode (MonotonicClock): jobs cost what they cost; the modeled cost is
// ignored and the hook's extra is slept off.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "sil/clock.hpp"

namespace sil {

using TaskId = std::size_t;

struct JobContext {
  TaskId task;
  std::uint64_t run;  // 0-based run index
  Nanos release;      // scheduled release time
  Nanos start;        // when the body began (>= release)
};

struct TaskSpec {
  std::string name;
  Nanos period_ns = 0;          // > 0
  Nanos phase_ns = 0;           // >= 0
  Nanos modeled_cost_ns = 0;    // >= 0, charged in deterministic mode
  std::function<void(const JobContext&)> body;
};

// Extra cost (ns) to add to one job. Called once per job before it runs.
using CostHook = std::function<Nanos(TaskId task, std::uint64_t run, Nanos release)>;
// Called before simulated time moves to `t` (idle jump or cost charge) so that
// other models, such as the bus, can process events up to `t` first.
using AdvanceHook = std::function<void(Nanos t)>;

struct JitterStats {
  std::uint64_t count = 0;
  Nanos p50 = 0;
  Nanos p99 = 0;
  Nanos max = 0;
};

// Nearest-rank percentiles: the p-th percentile of n samples is the sorted
// sample at rank ceil(p/100 * n). Empty input gives zeros.
JitterStats summarize_jitter(std::vector<Nanos> samples);

struct TaskStats {
  std::string name;
  std::uint64_t runs = 0;
  std::uint64_t deadline_misses = 0;
  JitterStats start_jitter;  // release-to-start latency
};

struct TraceEntry {
  TaskId task;
  std::uint64_t run;
  Nanos release;
  Nanos start;
  Nanos finish;
  bool missed;
};

class Scheduler {
 public:
  explicit Scheduler(Clock& clock) : clock_(clock) {}

  TaskId add_task(TaskSpec spec);  // throws std::invalid_argument on bad period/phase/cost
  void set_cost_hook(CostHook hook) { cost_hook_ = std::move(hook); }
  void set_advance_hook(AdvanceHook hook) { advance_hook_ = std::move(hook); }

  // Run every job released in [epoch, epoch + duration). The epoch is the clock
  // time at the first call; later calls continue from where the last one ended.
  void run_for(Nanos duration);

  TaskStats stats(TaskId id) const;
  const std::vector<TraceEntry>& trace() const { return trace_; }
  // FNV-1a over every trace entry; equal hashes mean bit-identical schedules.
  std::uint64_t trace_hash() const;

 private:
  struct Task {
    TaskSpec spec;
    Nanos next_release = 0;
    std::uint64_t runs = 0;
    std::uint64_t misses = 0;
    std::vector<Nanos> start_latency;
  };

  void advance_to(Nanos t);

  Clock& clock_;
  std::vector<Task> tasks_;
  std::vector<TraceEntry> trace_;
  CostHook cost_hook_;
  AdvanceHook advance_hook_;
  bool started_ = false;
  Nanos epoch_ = 0;
  Nanos end_ = 0;
};

}  // namespace sil
