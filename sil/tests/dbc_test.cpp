#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include "sil/generated/messages.hpp"

using namespace sil::dbc;

namespace {

std::vector<std::uint8_t> from_hex(const std::string& hex) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

const Signal* find_signal(const MessageInfo& m, std::string_view name) {
  for (const auto& s : m.signals) {
    if (s.name == name) return &s;
  }
  return nullptr;
}

struct GoldenCase {
  std::string message;
  std::vector<std::uint8_t> bytes;
  std::vector<std::pair<std::string, std::string>> values;
};

std::vector<GoldenCase> load_golden() {
  std::ifstream in(std::string(SIL_TESTDATA_DIR) + "/dbc_golden.txt");
  EXPECT_TRUE(in.good());
  std::vector<GoldenCase> cases;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ls(line);
    GoldenCase c;
    std::string hex;
    ls >> c.message >> hex;
    c.bytes = from_hex(hex);
    std::string kv;
    while (ls >> kv) {
      const auto eq = kv.find('=');
      c.values.emplace_back(kv.substr(0, eq), kv.substr(eq + 1));
    }
    cases.push_back(std::move(c));
  }
  return cases;
}

}  // namespace

// Generic, table-driven path: pack every signal named in the golden line and
// compare the bytes; then decode the bytes and compare the values.
TEST(DbcGolden, PackMatchesBytesAndDecodeMatchesValues) {
  const auto cases = load_golden();
  ASSERT_GE(cases.size(), 10U);
  for (const auto& c : cases) {
    SCOPED_TRACE(c.message);
    const MessageInfo* m = find_message(std::string_view(c.message));
    ASSERT_NE(m, nullptr);
    ASSERT_EQ(c.bytes.size(), m->dlc);

    std::vector<std::uint8_t> packed(m->dlc, 0);
    for (const auto& [name, text] : c.values) {
      const Signal* s = find_signal(*m, name);
      ASSERT_NE(s, nullptr) << name;
      std::uint64_t raw = 0;
      if (s->scale == 1.0 && s->offset == 0.0) {
        raw = s->is_signed ? encode_sint(*s, std::stoll(text)) : encode_uint(*s, std::stoull(text));
      } else {
        raw = encode_phys(*s, std::stod(text));
      }
      insert_raw(packed.data(), m->dlc, *s, raw);
    }
    EXPECT_EQ(packed, c.bytes);

    for (const auto& [name, text] : c.values) {
      const Signal* s = find_signal(*m, name);
      const std::uint64_t raw = extract_raw(c.bytes.data(), m->dlc, *s);
      if (s->scale == 1.0 && s->offset == 0.0) {
        if (s->is_signed) {
          EXPECT_EQ(decode_sint(*s, raw), std::stoll(text)) << name;
        } else {
          EXPECT_EQ(decode_uint(*s, raw), std::stoull(text)) << name;
        }
      } else {
        EXPECT_NEAR(decode_phys(*s, raw), std::stod(text), s->scale * 0.5) << name;
      }
    }
  }
}

TEST(DbcTyped, IdsAreCompileTimeConstants) {
  static_assert(PlantSensor::kId == 0x080);
  static_assert(ValveCmd::kId == 0x090);
  static_assert(EcuTelemetry::kId == 0x100);
  static_assert(PtpSync::kId == 0x7A0);
  static_assert(PtpDelayReq::kId == 0x7A1);
  static_assert(PtpDelayResp::kId == 0x7A2);
  static_assert(HarnessEvent::kId == 0x7F0);
  EXPECT_EQ(find_message(std::uint32_t{0x100})->name, "ECU_TELEMETRY");
  EXPECT_EQ(find_message(std::uint32_t{0x7E0}), nullptr);  // UDS is not a signal message
}

TEST(DbcTyped, TelemetryRoundTripMixesIntelAndMotorola) {
  EcuTelemetry t;
  t.fluid_temp = 71.25;
  t.setpoint = -5.5;
  t.valve_pos = 67.5;
  t.counter = 9;
  t.fault_flags = 258;
  const auto bytes = t.pack();
  const std::array<std::uint8_t, 8> expect{0x1b, 0xd5, 0xfd, 0xda, 0x8c, 0x9a, 0x02, 0x01};
  EXPECT_EQ(bytes, expect);
  const auto back = EcuTelemetry::unpack(bytes);
  ASSERT_TRUE(back.has_value());
  EXPECT_NEAR(back->fluid_temp, 71.25, 1e-9);
  EXPECT_NEAR(back->setpoint, -5.5, 1e-9);
  EXPECT_NEAR(back->valve_pos, 67.5, 1e-9);
  EXPECT_EQ(back->counter, 9U);
  EXPECT_EQ(back->fault_flags, 258U);
}

TEST(DbcTyped, FiftySixBitSignedTimestampAndSequenceAreExact) {
  PtpSync s;
  s.sync_t1_ns = 36028797018963967LL;  // 2^55 - 1: would not survive a double
  s.sync_seq = 200;
  auto back = PtpSync::unpack(s.pack());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->sync_t1_ns, 36028797018963967LL);
  EXPECT_EQ(back->sync_seq, 200U);
  s.sync_t1_ns = -5'000'000;  // an ECU clock that reads before the epoch
  back = PtpSync::unpack(s.pack());
  EXPECT_EQ(back->sync_t1_ns, -5'000'000);
  EXPECT_EQ(back->sync_seq, 200U);
}

TEST(DbcTyped, SignedFiftySixBitArgRoundTrips) {
  HarnessEvent e;
  e.event_code = 3;
  e.event_arg = -1500000;
  const auto back = HarnessEvent::unpack(e.pack());
  ASSERT_TRUE(back.has_value());
  EXPECT_EQ(back->event_arg, -1500000);
}

TEST(DbcTyped, ShortBufferIsRejected) {
  const std::array<std::uint8_t, 1> tiny{0};
  EXPECT_FALSE(ValveCmd::unpack(tiny).has_value());
}

TEST(DbcClamp, OutOfRangeSaturatesToRawLimits) {
  PlantSensor p;
  p.fluid_temp = 1000.0;  // raw 100000 > int16 max 32767
  EXPECT_NEAR(PlantSensor::unpack(p.pack())->fluid_temp, 327.67, 1e-9);
  p.fluid_temp = -1000.0;
  EXPECT_NEAR(PlantSensor::unpack(p.pack())->fluid_temp, -327.68, 1e-9);
  p.fluid_temp = std::numeric_limits<double>::infinity();
  EXPECT_NEAR(PlantSensor::unpack(p.pack())->fluid_temp, 327.67, 1e-9);

  ValveCmd v;
  v.valve_cmd = -3.0;  // unsigned: floor at raw 0
  EXPECT_EQ(v.pack()[0], 0);
  v.valve_cmd = 500.0;  // 12-bit max 4095 * 0.025
  EXPECT_NEAR(ValveCmd::unpack(v.pack())->valve_cmd, 4095 * 0.025, 1e-9);
  v.cmd_alive = 99;  // 4-bit integer field saturates at 15
  EXPECT_EQ(ValveCmd::unpack(v.pack())->cmd_alive, 15U);
}

TEST(DbcClamp, NanPacksAsRawZeroAndRoundingIsHalfAwayFromZero) {
  PlantSensor p;
  p.fluid_temp = std::nan("");
  EXPECT_EQ(p.pack()[0], 0);
  EXPECT_EQ(p.pack()[1], 0);
  p.fluid_temp = 0.005;  // exactly halfway in decimal: raw 0.5 -> 1 (ties away from zero)
  EXPECT_EQ(p.pack()[1], 1);
  p.fluid_temp = -0.0149;  // raw -1.49 -> -1
  EXPECT_EQ(PlantSensor::unpack(p.pack())->fluid_temp, -0.01);
}

TEST(DbcClamp, SignedIntegerFieldSaturates) {
  HarnessEvent e;
  e.event_arg = std::numeric_limits<std::int64_t>::max();
  EXPECT_EQ(HarnessEvent::unpack(e.pack())->event_arg, 36028797018963967LL);
  e.event_arg = std::numeric_limits<std::int64_t>::min();
  EXPECT_EQ(HarnessEvent::unpack(e.pack())->event_arg, -36028797018963968LL);
}
