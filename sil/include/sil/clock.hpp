#pragma once
// Time sources. All times are monotonic nanoseconds since an arbitrary epoch.

#include <cstdint>

namespace sil {

using Nanos = std::int64_t;

class Clock {
 public:
  virtual ~Clock() = default;
  virtual Nanos now_ns() const = 0;
  // Block until the clock reads at least `deadline`. Absolute deadlines only:
  // callers compute release = epoch + k * period, so sleep error never accumulates.
  virtual void sleep_until(Nanos deadline) = 0;
  // True when time only moves because the harness moves it (SimClock).
  virtual bool simulated() const noexcept = 0;
};

// Deterministic clock. Time moves only when the harness advances it, so two
// runs of the same program see identical timestamps.
// Epoch for candump timestamps: sim time 0 is 2023-11-14 22:13:20 UTC
// (Unix time 1700000000), see CandumpLogger.
class SimClock final : public Clock {
 public:
  explicit SimClock(Nanos start = 0) : now_(start) {}
  Nanos now_ns() const override { return now_; }
  void sleep_until(Nanos deadline) override;  // jumps forward; no-op if already past
  bool simulated() const noexcept override { return true; }
  void advance_to(Nanos t);                   // throws std::logic_error if t < now
  void advance_by(Nanos d) { advance_to(now_ + d); }

 private:
  Nanos now_;
};

// CLOCK_MONOTONIC.
//  Linux: sleep_until is clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME), retried on EINTR.
//  Other platforms (macOS has no TIMER_ABSTIME): an absolute-deadline loop. Each pass
//  recomputes remaining = deadline - now; it nanosleeps for most of that and spins for the
//  last kSpinNs. Only the deadline is trusted, never an accumulated relative sleep.
class MonotonicClock final : public Clock {
 public:
  static constexpr Nanos kSpinNs = 100'000;
  Nanos now_ns() const override;
  void sleep_until(Nanos deadline) override;
  bool simulated() const noexcept override { return false; }
};

}  // namespace sil
