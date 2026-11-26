#pragma once
// The ECU's view of time.
//
//   raw(t)  = t + t * drift_ppb / 1e9 + offset_ns     free-running oscillator counter
//   now(t)  = raw(t) + correction                     "software time", steered by time sync
//
// t is true (simulation) time. All integer arithmetic: no rounding differences between
// platforms. The oscillator error also stretches every ECU task period: a task that
// believes it runs every P of its own time runs every P / (1 + drift) of true time
// (scale_period). The software correction does not change task timing, as on a real
// MCU where a PTP servo adjusts a time base but not the crystal.

#include <cstdint>

#include "sil/clock.hpp"

namespace sil {

class EcuClock {
 public:
  EcuClock(std::int64_t drift_ppb, Nanos offset_ns) : drift_ppb_(drift_ppb), offset_(offset_ns) {}

  Nanos raw(Nanos true_now) const { return true_now + true_now * drift_ppb_ / kBillion + offset_; }
  Nanos now(Nanos true_now) const { return raw(true_now) + correction_; }
  Nanos true_offset(Nanos true_now) const { return now(true_now) - true_now; }
  void adjust(Nanos delta) { correction_ += delta; }
  Nanos correction() const { return correction_; }
  std::int64_t drift_ppb() const { return drift_ppb_; }

  // Convert a duration measured on the ECU's oscillator into true time, rounded to nearest.
  Nanos scale_period(Nanos ecu_duration) const {
    const std::int64_t den = kBillion + drift_ppb_;
    return (ecu_duration * kBillion + den / 2) / den;
  }

 private:
  static constexpr std::int64_t kBillion = 1'000'000'000;
  std::int64_t drift_ppb_;
  Nanos offset_;
  Nanos correction_ = 0;
};

}  // namespace sil
