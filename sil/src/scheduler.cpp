#include "sil/scheduler.hpp"

#include <algorithm>
#include <stdexcept>

namespace sil {

JitterStats summarize_jitter(std::vector<Nanos> samples) {
  JitterStats s;
  s.count = samples.size();
  if (samples.empty()) return s;
  std::sort(samples.begin(), samples.end());
  const auto rank = [&](std::uint64_t pct) {
    const std::uint64_t n = samples.size();
    const std::uint64_t r = (pct * n + 99) / 100;  // ceil(pct * n / 100)
    return samples[static_cast<std::size_t>(std::max<std::uint64_t>(r, 1) - 1)];
  };
  s.p50 = rank(50);
  s.p99 = rank(99);
  s.max = samples.back();
  return s;
}

TaskId Scheduler::add_task(TaskSpec spec) {
  if (spec.period_ns <= 0) throw std::invalid_argument("period must be positive");
  if (spec.phase_ns < 0 || spec.modeled_cost_ns < 0) {
    throw std::invalid_argument("phase and cost must be non-negative");
  }
  if (started_) throw std::logic_error("add tasks before the first run_for");
  tasks_.push_back(Task{std::move(spec), 0, 0, 0, {}});
  return tasks_.size() - 1;
}

void Scheduler::advance_to(Nanos t) {
  if (t <= clock_.now_ns()) return;
  if (advance_hook_ && clock_.simulated()) advance_hook_(t);
  clock_.sleep_until(t);
}

void Scheduler::run_for(Nanos duration) {
  if (!started_) {
    started_ = true;
    epoch_ = clock_.now_ns();
    end_ = epoch_;
    for (auto& t : tasks_) t.next_release = epoch_ + t.spec.phase_ns;
  }
  end_ += duration;

  for (;;) {
    const Nanos now = clock_.now_ns();
    Task* pick = nullptr;
    TaskId pick_id = 0;
    Nanos earliest = end_;
    for (TaskId i = 0; i < tasks_.size(); ++i) {
      Task& t = tasks_[i];
      if (t.next_release >= end_) continue;  // nothing left to release in this run
      if (t.next_release <= now) {
        pick = &t;
        pick_id = i;
        break;  // lowest id wins
      }
      earliest = std::min(earliest, t.next_release);
    }
    if (pick == nullptr) {
      if (earliest >= end_) break;  // all tasks exhausted
      advance_to(earliest);         // idle until the next release
      continue;
    }

    const Nanos release = pick->next_release;
    const std::uint64_t run = pick->runs;
    pick->next_release += pick->spec.period_ns;

    const Nanos start = clock_.now_ns();
    const Nanos extra = cost_hook_ ? cost_hook_(pick_id, run, release) : 0;
    if (pick->spec.body) pick->spec.body(JobContext{pick_id, run, release, start});
    if (clock_.simulated()) {
      advance_to(start + pick->spec.modeled_cost_ns + extra);
    } else if (extra > 0) {
      clock_.sleep_until(clock_.now_ns() + extra);
    }
    const Nanos finish = clock_.now_ns();

    const bool missed = finish > release + pick->spec.period_ns;
    ++pick->runs;
    if (missed) ++pick->misses;
    pick->start_latency.push_back(start - release);
    trace_.push_back(TraceEntry{pick_id, run, release, start, finish, missed});
  }
}

TaskStats Scheduler::stats(TaskId id) const {
  const Task& t = tasks_.at(id);
  return TaskStats{t.spec.name, t.runs, t.misses, summarize_jitter(t.start_latency)};
}

std::uint64_t Scheduler::trace_hash() const {
  std::uint64_t h = 1469598103934665603ULL;
  const auto mix = [&h](std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
      h ^= (v >> (8 * i)) & 0xFFU;
      h *= 1099511628211ULL;
    }
  };
  for (const auto& e : trace_) {
    mix(e.task);
    mix(e.run);
    mix(static_cast<std::uint64_t>(e.release));
    mix(static_cast<std::uint64_t>(e.start));
    mix(static_cast<std::uint64_t>(e.finish));
    mix(e.missed ? 1 : 0);
  }
  return h;
}

}  // namespace sil
