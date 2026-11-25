#include <gtest/gtest.h>

#include <sstream>
#include <vector>

#include "sil/candump_logger.hpp"
#include "sil/in_process_bus.hpp"

using namespace sil;

namespace {
CanFrame frame(std::uint32_t id, std::initializer_list<std::uint8_t> bytes) {
  const std::vector<std::uint8_t> v(bytes);
  return make_frame(id, v);
}
}  // namespace

TEST(CandumpLogger, ExactLineFormat) {
  std::ostringstream out;
  CandumpLogger log("vcan0", out);
  log.log(frame(0x123, {0xDE, 0xAD, 0xBE, 0xEF}), 123'456'000);
  EXPECT_EQ(out.str(), "(1700000000.123456) vcan0 123#DEADBEEF\n");
}

TEST(CandumpLogger, PadsIdsEmptyDataAndTruncatesToMicroseconds) {
  std::ostringstream unused;
  CandumpLogger log("vcan0", unused);
  EXPECT_EQ(log.format(frame(0x80, {0x0A, 0x5A, 0x03}), 0), "(1700000000.000000) vcan0 080#0A5A03");
  EXPECT_EQ(log.format(frame(0x7F0, {}), 999), "(1700000000.000000) vcan0 7F0#");
  EXPECT_EQ(log.format(frame(0x7F0, {1}), 1'999'999'999), "(1700000001.999999) vcan0 7F0#01");
}

TEST(CandumpLogger, CustomEpoch) {
  std::ostringstream out;
  CandumpLogger log("can1", out, 5'000'000'000LL);
  log.log(frame(0x001, {0xFF}), 250'000'000);
  EXPECT_EQ(out.str(), "(5.250000) can1 001#FF\n");
}

TEST(CandumpLogger, TapsTheBusAtDeliveryTime) {
  InProcessBus bus;
  std::ostringstream out;
  CandumpLogger log("vcan0", out);
  bus.add_tap(log.tap());
  const NodeId a = bus.attach("a", nullptr);
  bus.attach("b", nullptr);
  bus.transmit(a, frame(0x100, {1, 2}), 1'000'000);
  bus.poll(10'000'000);
  // 2 data bytes: 16 + 44 + floor(49 / 4) = 72 bits = 144 us at 500 kbit/s.
  EXPECT_EQ(out.str(), "(1700000000.001144) vcan0 100#0102\n");
}
