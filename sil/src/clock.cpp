#include "sil/clock.hpp"

#include <time.h>

#include <cerrno>
#include <stdexcept>

namespace sil {

void SimClock::advance_to(Nanos t) {
  if (t < now_) throw std::logic_error("SimClock cannot move backwards");
  now_ = t;
}

void SimClock::sleep_until(Nanos deadline) {
  if (deadline > now_) now_ = deadline;
}

Nanos MonotonicClock::now_ns() const {
  timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<Nanos>(ts.tv_sec) * 1'000'000'000 + ts.tv_nsec;
}

void MonotonicClock::sleep_until(Nanos deadline) {
#if defined(__linux__)
  timespec ts{};
  ts.tv_sec = static_cast<time_t>(deadline / 1'000'000'000);
  ts.tv_nsec = static_cast<long>(deadline % 1'000'000'000);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
  }
#else
  for (;;) {
    const Nanos remaining = deadline - now_ns();
    if (remaining <= 0) return;
    if (remaining > kSpinNs) {
      timespec ts{};
      const Nanos coarse = remaining - kSpinNs;
      ts.tv_sec = static_cast<time_t>(coarse / 1'000'000'000);
      ts.tv_nsec = static_cast<long>(coarse % 1'000'000'000);
      nanosleep(&ts, nullptr);  // interruption is fine: the loop re-checks the deadline
    }
  }
#endif
}

}  // namespace sil
