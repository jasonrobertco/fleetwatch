#pragma once
// The UDS requests the ECU understands, as a pure function from request bytes to
// response bytes.
//
//   19 02 <mask>  ReadDTCInformation / reportDTCByStatusMask
//        -> 59 02 <availability mask> then one 4-byte record (DTC high, mid, low,
//           status) for every DTC whose status & mask != 0.
//   19 <other>    -> 7F 19 12 subFunctionNotSupported
//   19 02 (wrong length) -> 7F 19 13 incorrectMessageLengthOrInvalidFormat
//   any other SID -> 7F <SID> 11 serviceNotSupported
// The response layouts are what fleetwatch.diagnostics / fleetwatch.uds parse.

#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace sil {

struct DtcRecord {
  std::uint32_t dtc;  // 24 bit
  std::uint8_t status;
};

namespace uds {
inline constexpr std::uint8_t kReadDtcInformation = 0x19;
inline constexpr std::uint8_t kReportByStatusMask = 0x02;
inline constexpr std::uint8_t kNegativeResponse = 0x7F;
inline constexpr std::uint8_t kNrcServiceNotSupported = 0x11;
inline constexpr std::uint8_t kNrcSubFunctionNotSupported = 0x12;
inline constexpr std::uint8_t kNrcIncorrectLength = 0x13;
}  // namespace uds

class UdsServer {
 public:
  using DtcSource = std::function<std::vector<DtcRecord>()>;
  UdsServer(DtcSource source, std::uint8_t availability_mask)
      : source_(std::move(source)), availability_mask_(availability_mask) {}

  std::vector<std::uint8_t> handle(std::span<const std::uint8_t> request) const;

 private:
  DtcSource source_;
  std::uint8_t availability_mask_;
};

// Tester-side parse of a positive 19 02 response. nullopt if malformed.
struct DtcReport {
  std::uint8_t availability_mask = 0;
  std::vector<DtcRecord> records;
};
bool parse_dtc_report(std::span<const std::uint8_t> response, DtcReport& out);

}  // namespace sil
