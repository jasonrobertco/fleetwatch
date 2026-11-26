#pragma once
// Diagnostic tester node: sends UDS 19 02 FF (reportDTCByStatusMask, all bits) on a
// fixed poll period and reassembles the ISO-TP response.
//
// The poll period is the measurement resolution for "when did the DTC become
// visible": a DTC that confirms just after a poll is seen one period later.
// A poll that finds the previous request still unanswered counts it as missed.

#include <cstdint>
#include <optional>
#include <vector>

#include "sil/bus.hpp"
#include "sil/ecu.hpp"
#include "sil/isotp.hpp"
#include "sil/uds_server.hpp"

namespace sil {

struct TesterCounters {
  std::uint64_t requests_sent = 0;
  std::uint64_t positive_responses = 0;
  std::uint64_t negative_responses = 0;
  std::uint64_t malformed_responses = 0;
  std::uint64_t missed_responses = 0;
};

class Tester {
 public:
  explicit Tester(Bus& bus, Nanos n_cr = 1'000'000'000);

  void poll(Nanos now);  // the poll task: tick timers, then send the next request
  // Send an arbitrary request (for negative-response tests).
  void request(std::span<const std::uint8_t> bytes, Nanos now);

  NodeId node() const { return node_; }
  const TesterCounters& counters() const { return counters_; }
  const std::optional<DtcReport>& last_report() const { return last_report_; }
  const std::vector<std::uint8_t>& last_response() const { return last_response_; }
  const IsoTpEndpoint& isotp() const { return isotp_; }

 private:
  void on_message(std::span<const std::uint8_t> m, Nanos now);

  Bus& bus_;
  NodeId node_ = 0;
  IsoTpEndpoint isotp_;
  TesterCounters counters_;
  bool awaiting_ = false;
  std::optional<DtcReport> last_report_;
  std::vector<std::uint8_t> last_response_;
};

}  // namespace sil
