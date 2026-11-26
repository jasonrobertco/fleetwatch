#include "sil/uds_server.hpp"

namespace sil {

namespace {
std::vector<std::uint8_t> negative(std::uint8_t sid, std::uint8_t nrc) {
  return {uds::kNegativeResponse, sid, nrc};
}
}  // namespace

std::vector<std::uint8_t> UdsServer::handle(std::span<const std::uint8_t> request) const {
  if (request.empty()) return negative(0x00, uds::kNrcIncorrectLength);
  const std::uint8_t sid = request[0];
  if (sid != uds::kReadDtcInformation) return negative(sid, uds::kNrcServiceNotSupported);
  if (request.size() < 2) return negative(sid, uds::kNrcIncorrectLength);
  if (request[1] != uds::kReportByStatusMask) return negative(sid, uds::kNrcSubFunctionNotSupported);
  if (request.size() != 3) return negative(sid, uds::kNrcIncorrectLength);

  const std::uint8_t mask = request[2];
  std::vector<std::uint8_t> out{static_cast<std::uint8_t>(sid + 0x40), uds::kReportByStatusMask,
                                availability_mask_};
  for (const DtcRecord& r : source_()) {
    if ((r.status & mask) == 0) continue;
    out.push_back(static_cast<std::uint8_t>(r.dtc >> 16));
    out.push_back(static_cast<std::uint8_t>(r.dtc >> 8));
    out.push_back(static_cast<std::uint8_t>(r.dtc));
    out.push_back(r.status);
  }
  return out;
}

bool parse_dtc_report(std::span<const std::uint8_t> r, DtcReport& out) {
  if (r.size() < 3 || r[0] != 0x59 || r[1] != uds::kReportByStatusMask) return false;
  if ((r.size() - 3) % 4 != 0) return false;
  out.availability_mask = r[2];
  out.records.clear();
  for (std::size_t i = 3; i < r.size(); i += 4) {
    out.records.push_back(DtcRecord{(static_cast<std::uint32_t>(r[i]) << 16) |
                                        (static_cast<std::uint32_t>(r[i + 1]) << 8) | r[i + 2],
                                    r[i + 3]});
  }
  return true;
}

}  // namespace sil
