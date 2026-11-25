#include "sil/candump_logger.hpp"

#include <cstdio>
#include <ostream>

namespace sil {

std::string CandumpLogger::format(const CanFrame& frame, Nanos sim_ns) const {
  const Nanos unix_ns = epoch_ + sim_ns;
  const long long sec = unix_ns / 1'000'000'000;
  const long long usec = (unix_ns % 1'000'000'000) / 1'000;
  char head[64];
  std::snprintf(head, sizeof head, "(%lld.%06lld) ", sec, usec);
  char id[16];
  std::snprintf(id, sizeof id, "%03X#", static_cast<unsigned>(frame.id));
  std::string line = head;
  line += interface_;
  line += ' ';
  line += id;
  for (std::uint8_t i = 0; i < frame.dlc; ++i) {
    char b[4];
    std::snprintf(b, sizeof b, "%02X", static_cast<unsigned>(frame.data[i]));
    line += b;
  }
  return line;
}

void CandumpLogger::log(const CanFrame& frame, Nanos sim_ns) {
  out_ << format(frame, sim_ns) << '\n';
}

}  // namespace sil
