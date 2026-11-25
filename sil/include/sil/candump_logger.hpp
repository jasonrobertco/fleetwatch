#pragma once
// Writes `candump -L` lines:  (1700000000.123456) vcan0 123#DEADBEEF
//
// Timestamp epoch: simulated time 0 maps to Unix time 1700000000 s
// (2023-11-14 22:13:20 UTC) by default, so a sim log looks like a real capture and
// stays reproducible. The fractional part is microseconds, truncated (not rounded).
// IDs print as at least 3 uppercase hex digits, data as uppercase hex with no
// separators; a frame with no data prints as `123#`.

#include <iosfwd>
#include <utility>
#include <string>

#include "sil/bus.hpp"

namespace sil {

inline constexpr Nanos kDefaultLogEpochNs = 1'700'000'000LL * 1'000'000'000LL;

class CandumpLogger {
 public:
  CandumpLogger(std::string interface_name, std::ostream& out,
                Nanos epoch_unix_ns = kDefaultLogEpochNs)
      : interface_(std::move(interface_name)), out_(out), epoch_(epoch_unix_ns) {}

  void log(const CanFrame& frame, Nanos sim_ns);
  std::string format(const CanFrame& frame, Nanos sim_ns) const;
  // For Bus::add_tap.
  Bus::RxHandler tap() {
    return [this](const CanFrame& f, Nanos t) { log(f, t); };
  }

 private:
  std::string interface_;
  std::ostream& out_;
  Nanos epoch_;
};

}  // namespace sil
