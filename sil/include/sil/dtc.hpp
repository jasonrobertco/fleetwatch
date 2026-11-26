#pragma once
// One diagnostic trouble code and its ISO 14229 status byte.
//
//   bit0 testFailed                         the last monitor run failed
//   bit1 testFailedThisOperationCycle       some run failed since the cycle started
//   bit2 pendingDTC                         failed this cycle, not yet confirmed
//   bit3 confirmedDTC                       failed kConfirmRuns runs in a row (latched)
//   bit6 testNotCompletedThisOperationCycle set at cycle start, cleared by the first run
// Bits 4, 5 and 7 (since last clear, warning indicator) are not modelled and stay 0.
// There is one operation cycle per simulation run and no ClearDiagnosticInformation.
//
// Confirmation is a plain debounce, a stand-in: the real rule is OEM-defined.

#include <cstdint>

namespace sil {

namespace dtc_bit {
inline constexpr std::uint8_t kTestFailed = 0x01;
inline constexpr std::uint8_t kTestFailedThisCycle = 0x02;
inline constexpr std::uint8_t kPending = 0x04;
inline constexpr std::uint8_t kConfirmed = 0x08;
inline constexpr std::uint8_t kTestNotCompletedThisCycle = 0x40;
inline constexpr std::uint8_t kSupportedMask = 0x4F;  // what this ECU can ever set
}  // namespace dtc_bit

class Dtc {
 public:
  Dtc(std::uint32_t code, unsigned confirm_runs) : code_(code), confirm_runs_(confirm_runs) {}

  void start_operation_cycle() {
    status_ = dtc_bit::kTestNotCompletedThisCycle;
    consecutive_fails_ = 0;
  }

  // One monitor run.
  void report(bool failed) {
    status_ &= static_cast<std::uint8_t>(~dtc_bit::kTestNotCompletedThisCycle);
    if (failed) {
      status_ |= dtc_bit::kTestFailed | dtc_bit::kTestFailedThisCycle;
      if ((status_ & dtc_bit::kConfirmed) == 0) status_ |= dtc_bit::kPending;
      if (++consecutive_fails_ >= confirm_runs_) {
        status_ |= dtc_bit::kConfirmed;
        status_ &= static_cast<std::uint8_t>(~dtc_bit::kPending);
      }
    } else {
      status_ &= static_cast<std::uint8_t>(~dtc_bit::kTestFailed);
      consecutive_fails_ = 0;
    }
  }

  std::uint32_t code() const { return code_; }
  std::uint8_t status() const { return status_; }
  bool failing() const { return (status_ & dtc_bit::kTestFailed) != 0; }
  bool confirmed() const { return (status_ & dtc_bit::kConfirmed) != 0; }

 private:
  std::uint32_t code_;
  unsigned confirm_runs_;
  std::uint8_t status_ = dtc_bit::kTestNotCompletedThisCycle;
  unsigned consecutive_fails_ = 0;
};

}  // namespace sil
