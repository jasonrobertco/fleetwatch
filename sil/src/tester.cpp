#include "sil/tester.hpp"

namespace sil {

namespace {
IsoTpEndpoint::Config tester_config(Nanos n_cr) {
  IsoTpEndpoint::Config c;
  c.tx_id = kUdsRequestId;
  c.rx_id = kUdsResponseId;
  c.n_cr = n_cr;
  return c;
}
}  // namespace

Tester::Tester(Bus& bus, Nanos n_cr)
    : bus_(bus),
      isotp_(tester_config(n_cr),
             [this](const CanFrame& f, Nanos now) { bus_.transmit(node_, f, now); },
             [this](std::span<const std::uint8_t> m, Nanos now) { on_message(m, now); }) {
  node_ = bus_.attach("tester", [this](const CanFrame& f, Nanos when) {
    if (f.id == kUdsResponseId) isotp_.on_frame(f, when);
  });
}

void Tester::request(std::span<const std::uint8_t> bytes, Nanos now) {
  if (awaiting_) ++counters_.missed_responses;
  isotp_.abort_send();
  isotp_.send(bytes, now);
  ++counters_.requests_sent;
  awaiting_ = true;
}

void Tester::poll(Nanos now) {
  isotp_.tick(now);
  static constexpr std::uint8_t kReq[] = {uds::kReadDtcInformation, uds::kReportByStatusMask, 0xFF};
  request(kReq, now);
}

void Tester::on_message(std::span<const std::uint8_t> m, Nanos) {
  awaiting_ = false;
  last_response_.assign(m.begin(), m.end());
  if (!m.empty() && m[0] == uds::kNegativeResponse) {
    ++counters_.negative_responses;
    return;
  }
  DtcReport r;
  if (parse_dtc_report(m, r)) {
    ++counters_.positive_responses;
    last_report_ = std::move(r);
  } else {
    ++counters_.malformed_responses;
  }
}

}  // namespace sil
