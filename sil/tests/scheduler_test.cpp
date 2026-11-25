#include <gtest/gtest.h>

#include <vector>

#include "sil/clock.hpp"
#include "sil/scheduler.hpp"

using namespace sil;

namespace {
constexpr Nanos kUs = 1'000;
constexpr Nanos kMs = 1'000'000;

// 1 kHz control (cost 200 us) and 100 Hz telemetry (cost 300 us, phase 2 ms).
std::uint64_t run_reference(Nanos duration, std::vector<TraceEntry>* trace = nullptr) {
  SimClock clock;
  Scheduler s(clock);
  s.add_task({"control", kMs, 0, 200 * kUs, nullptr});
  s.add_task({"telemetry", 10 * kMs, 2 * kMs, 300 * kUs, nullptr});
  s.run_for(duration);
  if (trace) *trace = s.trace();
  return s.trace_hash();
}
}  // namespace

TEST(SimClock, SleepJumpsForwardAndNeverBack) {
  SimClock c(100);
  c.sleep_until(50);
  EXPECT_EQ(c.now_ns(), 100);
  c.sleep_until(250);
  EXPECT_EQ(c.now_ns(), 250);
  EXPECT_THROW(c.advance_to(10), std::logic_error);
}

TEST(Scheduler, ReleaseTimesAreExactAndAbsolute) {
  SimClock clock(5 * kMs);  // non-zero epoch
  Scheduler s(clock);
  s.add_task({"control", kMs, 0, 200 * kUs, nullptr});
  s.add_task({"telemetry", 10 * kMs, 2 * kMs, 300 * kUs, nullptr});
  s.run_for(20 * kMs);
  std::uint64_t ctl = 0, tel = 0;
  for (const auto& e : s.trace()) {
    if (e.task == 0) {
      EXPECT_EQ(e.release, 5 * kMs + static_cast<Nanos>(ctl++) * kMs);
    } else {
      EXPECT_EQ(e.release, 5 * kMs + 2 * kMs + static_cast<Nanos>(tel++) * 10 * kMs);
    }
  }
  EXPECT_EQ(ctl, 20U);
  EXPECT_EQ(tel, 2U);
  EXPECT_EQ(s.stats(0).deadline_misses, 0U);
  EXPECT_EQ(s.stats(1).deadline_misses, 0U);
}

TEST(Scheduler, LowerIdRunsFirstAndLaterTaskSeesQueueingDelayExactly) {
  SimClock clock;
  Scheduler s(clock);
  s.add_task({"control", kMs, 0, 200 * kUs, nullptr});
  s.add_task({"telemetry", 10 * kMs, 0, 300 * kUs, nullptr});
  s.run_for(kMs);
  ASSERT_EQ(s.trace().size(), 2U);
  EXPECT_EQ(s.trace()[0].task, 0U);
  EXPECT_EQ(s.trace()[0].start, 0);
  EXPECT_EQ(s.trace()[1].task, 1U);
  EXPECT_EQ(s.trace()[1].start, 200 * kUs);  // waited for control
  EXPECT_EQ(s.stats(1).start_jitter.max, 200 * kUs);
  EXPECT_EQ(s.stats(0).start_jitter.max, 0);
}

TEST(Scheduler, TwoIdenticalRunsGiveBitIdenticalTraces) {
  const auto a = run_reference(100 * kMs);
  const auto b = run_reference(100 * kMs);
  EXPECT_EQ(a, b);
  EXPECT_NE(a, run_reference(101 * kMs));
}

TEST(Scheduler, CostBeyondPeriodRecordsMisses) {
  SimClock clock;
  Scheduler s(clock);
  s.add_task({"hog", kMs, 0, 1500 * kUs, nullptr});
  s.run_for(10 * kMs);
  const auto st = s.stats(0);
  EXPECT_EQ(st.runs, 10U);
  EXPECT_EQ(st.deadline_misses, 10U);
  EXPECT_EQ(st.start_jitter.max, 4500 * kUs);  // backlog grows 0.5 ms per run
}

TEST(Scheduler, CostHookAddsLatencyToOneJobOnly) {
  SimClock clock;
  Scheduler s(clock);
  s.add_task({"control", kMs, 0, 200 * kUs, nullptr});
  s.set_cost_hook([](TaskId, std::uint64_t run, Nanos) { return run == 3 ? 2 * kMs : 0; });
  s.run_for(10 * kMs);
  EXPECT_EQ(s.stats(0).deadline_misses, 2U);  // spiked job (finishes at 5.2 ms) and its successor
  EXPECT_TRUE(s.trace()[3].missed);
  EXPECT_FALSE(s.trace()[9].missed);
}

TEST(Scheduler, AdvanceHookSeesEveryTimeJump) {
  SimClock clock;
  Scheduler s(clock);
  s.add_task({"t", kMs, 0, 100 * kUs, nullptr});
  std::vector<Nanos> seen;
  s.set_advance_hook([&](Nanos t) { seen.push_back(t); });
  s.run_for(2 * kMs);
  EXPECT_EQ(seen, (std::vector<Nanos>{100 * kUs, kMs, kMs + 100 * kUs}));
}

TEST(Scheduler, BodyRunsAtItsStartTime) {
  SimClock clock;
  Scheduler s(clock);
  std::vector<Nanos> starts;
  s.add_task({"t", kMs, 0, 100 * kUs, [&](const JobContext& c) {
                EXPECT_EQ(clock.now_ns(), c.start);
                starts.push_back(c.start);
              }});
  s.run_for(3 * kMs);
  EXPECT_EQ(starts, (std::vector<Nanos>{0, kMs, 2 * kMs}));
}

TEST(Scheduler, RejectsBadSpecs) {
  SimClock clock;
  Scheduler s(clock);
  EXPECT_THROW(s.add_task({"x", 0, 0, 0, nullptr}), std::invalid_argument);
  EXPECT_THROW(s.add_task({"x", 1, -1, 0, nullptr}), std::invalid_argument);
}

TEST(JitterStats, NearestRankOnKnownSamples) {
  std::vector<Nanos> v;
  for (Nanos i = 100; i >= 1; --i) v.push_back(i);  // unsorted on purpose
  const auto s = summarize_jitter(v);
  EXPECT_EQ(s.count, 100U);
  EXPECT_EQ(s.p50, 50);
  EXPECT_EQ(s.p99, 99);
  EXPECT_EQ(s.max, 100);

  const auto three = summarize_jitter({5, 1, 3});
  EXPECT_EQ(three.p50, 3);  // rank ceil(1.5) = 2
  EXPECT_EQ(three.p99, 5);  // rank ceil(2.97) = 3
  EXPECT_EQ(three.max, 5);

  const auto none = summarize_jitter({});
  EXPECT_EQ(none.count, 0U);
  EXPECT_EQ(none.max, 0);
}

TEST(MonotonicClock, SleepUntilNeverReturnsEarly) {
  MonotonicClock c;
  const Nanos a = c.now_ns();
  c.sleep_until(a + 2 * kMs);
  EXPECT_GE(c.now_ns(), a + 2 * kMs);
  c.sleep_until(a);  // deadline in the past returns at once
}

TEST(Scheduler, RealTimeModeKeepsAbsoluteReleases) {
  MonotonicClock clock;
  Scheduler s(clock);
  int runs = 0;
  s.add_task({"t", kMs, 0, 0, [&](const JobContext&) { ++runs; }});
  const Nanos epoch = clock.now_ns();
  s.run_for(5 * kMs);
  EXPECT_EQ(runs, 5);
  // Releases are epoch + k * period no matter how late each job started.
  const Nanos first = s.trace()[0].release;
  EXPECT_GE(first, epoch);
  for (std::size_t k = 0; k < s.trace().size(); ++k) {
    EXPECT_EQ(s.trace()[k].release, first + static_cast<Nanos>(k) * kMs);
    EXPECT_GE(s.trace()[k].start, s.trace()[k].release);
  }
}
