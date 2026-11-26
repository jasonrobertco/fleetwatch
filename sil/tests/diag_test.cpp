#include <gtest/gtest.h>

#include <cctype>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include "sil/ecu.hpp"
#include "sil/generated/messages.hpp"
#include "sil/in_process_bus.hpp"
#include "sil/tester.hpp"

using namespace sil;

namespace {
constexpr Nanos kMs = 1'000'000;

std::vector<std::uint8_t> from_hex(const std::string& hex) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<std::uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}
std::string to_hex(std::span<const std::uint8_t> b) {
  std::string s;
  char t[3];
  for (auto x : b) {
    std::snprintf(t, sizeof t, "%02X", x);
    s += t;
  }
  return s;
}

struct GoldenFrame {
  char producer;  // 'P' built by the Python side, 'C' built by the C++ side
  std::uint32_t id;
  std::string hex;
};
struct GoldenCase {
  std::string state;  // initial | pass | stuck | none
  std::string response_hex;
  std::vector<GoldenFrame> frames;
};

std::map<std::string, GoldenCase> load_golden() {
  std::ifstream in(std::string(SIL_TESTDATA_DIR) + "/isotp_uds_golden.txt");
  EXPECT_TRUE(in.good());
  std::map<std::string, GoldenCase> cases;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    std::istringstream ls(line);
    std::string kind, name;
    ls >> kind >> name;
    GoldenCase& c = cases[name];
    if (kind == "state") ls >> c.state;
    if (kind == "resp") ls >> c.response_hex;
    if (kind == "frame") {
      std::string who, id, hex;
      ls >> who >> id >> hex;
      for (auto& ch : hex) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
      c.frames.push_back({who[0], static_cast<std::uint32_t>(std::stoul(id, nullptr, 16)), hex});
    }
  }
  return cases;
}

// An ECU on a bus with a fake plant that can repeat one sensor value, plus a
// listener that records every frame in arrival order.
struct Rig {
  InProcessBus bus;
  Ecu ecu;
  NodeId injector;   // plays the Python tester and the fake plant
  Nanos now = 0;
  std::vector<std::pair<std::uint32_t, std::string>> seen;

  Rig() : ecu(bus, EcuConfig{}) {
    injector = bus.attach("inject", nullptr);
    bus.add_tap([this](const CanFrame& f, Nanos) { seen.emplace_back(f.id, to_hex(f.payload())); });
  }
  void advance(Nanos d) {
    now += d;
    bus.poll(now);
  }
  void inject(const CanFrame& f) {
    bus.transmit(injector, f, now);
    advance(5 * kMs);
  }
  void make_stuck_confirmed() {
    for (int i = 0; i < 12; ++i) {
      dbc::PlantSensor s;
      s.fluid_temp = 50.0;
      s.sensor_seq = static_cast<std::uint64_t>(i);
      bus.transmit(injector, make_frame(dbc::PlantSensor::kId, s.pack()), now);
      advance(kMs);
    }
    for (unsigned i = 0; i < 6; ++i) {
      ecu.monitor_step(now);
      advance(10 * kMs);
    }
  }
};
}  // namespace

TEST(UdsGolden, EcuAnswersPythonBuiltFramesWithExactlyTheRecordedBytes) {
  const auto cases = load_golden();
  ASSERT_GE(cases.size(), 5U);
  for (const auto& [name, c] : cases) {
    if (c.state == "none") continue;  // pure ISO-TP case, covered below
    SCOPED_TRACE(name);
    Rig r;
    if (c.state == "pass") {
      r.ecu.monitor_step(r.now);
    } else if (c.state == "stuck") {
      r.make_stuck_confirmed();
    } else {
      ASSERT_EQ(c.state, "initial");
    }
    r.seen.clear();
    std::vector<std::pair<std::uint32_t, std::string>> want_ecu;
    for (const auto& f : c.frames) {
      if (f.producer == 'P') {
        r.inject(make_frame(f.id, from_hex(f.hex)));
      } else {
        want_ecu.emplace_back(f.id, f.hex);
      }
    }
    std::vector<std::pair<std::uint32_t, std::string>> got_ecu;
    for (const auto& s : r.seen) {
      if (s.first == kUdsResponseId) got_ecu.push_back(s);
    }
    EXPECT_EQ(got_ecu, want_ecu);
  }
}

TEST(UdsGolden, IsoTpSenderMatchesPythonSegmentationAndPythonFramesReassemble) {
  const auto cases = load_golden();
  const auto& c = cases.at("isotp_long");
  ASSERT_EQ(c.state, "none");
  const auto payload = from_hex(c.response_hex);
  std::vector<std::string> c_frames, py_frames;
  for (const auto& f : c.frames) (f.producer == 'C' ? c_frames : py_frames).push_back(f.hex);

  // C++ sender -> golden C frames; the Python flow control is the first P frame.
  std::vector<CanFrame> sent;
  IsoTpEndpoint::Config cfg;
  cfg.tx_id = 0x7E8;
  cfg.rx_id = 0x7E0;
  IsoTpEndpoint sender(cfg, [&](const CanFrame& f, Nanos) { sent.push_back(f); }, nullptr);
  ASSERT_TRUE(sender.send(payload, 0));
  ASSERT_EQ(sent.size(), 1U);
  sender.on_frame(make_frame(0x7E0, from_hex(py_frames.at(0))), 0);  // Python's flow control
  std::vector<std::string> got;
  for (const auto& f : sent) got.push_back(to_hex(f.payload()));
  EXPECT_EQ(got, c_frames);

  // Python segmentation -> C++ receiver.
  std::vector<std::vector<std::uint8_t>> msgs;
  std::vector<CanFrame> fc_out;
  IsoTpEndpoint::Config rcfg;
  rcfg.tx_id = 0x7E0;
  rcfg.rx_id = 0x7E8;
  IsoTpEndpoint receiver(rcfg, [&](const CanFrame& f, Nanos) { fc_out.push_back(f); },
                         [&](std::span<const std::uint8_t> m, Nanos) { msgs.emplace_back(m.begin(), m.end()); });
  for (const auto& f : c.frames) {
    if (f.producer == 'P' && f.id == 0x7E8) receiver.on_frame(make_frame(f.id, from_hex(f.hex)), 0);
  }
  ASSERT_EQ(msgs.size(), 1U);
  EXPECT_EQ(msgs[0], payload);
  ASSERT_EQ(fc_out.size(), 1U);
  EXPECT_EQ(to_hex(fc_out[0].payload()), py_frames.at(0));  // C++ flow control == Python's
}

TEST(Diag, TesterSeesInitialStatusThenAllClear) {
  InProcessBus bus;
  Ecu ecu(bus, EcuConfig{});
  Tester tester(bus);
  tester.poll(0);
  bus.poll(10 * kMs);
  ASSERT_TRUE(tester.last_report().has_value());
  EXPECT_EQ(tester.last_report()->availability_mask, 0x4F);
  ASSERT_EQ(tester.last_report()->records.size(), 3U);
  EXPECT_EQ(tester.last_report()->records[0].dtc, 0x01181CU);
  for (const auto& r : tester.last_report()->records) EXPECT_EQ(r.status, 0x40);
  ecu.monitor_step(10 * kMs);
  bus.poll(11 * kMs);
  tester.poll(20 * kMs);
  bus.poll(30 * kMs);
  EXPECT_TRUE(tester.last_report()->records.empty());
  EXPECT_EQ(tester.counters().positive_responses, 2U);
  EXPECT_EQ(tester.counters().missed_responses, 0U);
}

TEST(Diag, UnsupportedRequestsGetNegativeResponses) {
  InProcessBus bus;
  Ecu ecu(bus, EcuConfig{});
  Tester tester(bus);
  const std::vector<std::uint8_t> bad_service{0x22, 0xF1, 0x90};
  tester.request(bad_service, 0);
  bus.poll(5 * kMs);
  EXPECT_EQ(tester.last_response(), (std::vector<std::uint8_t>{0x7F, 0x22, 0x11}));
  const std::vector<std::uint8_t> bad_sub{0x19, 0x01, 0xFF};
  tester.request(bad_sub, 5 * kMs);
  bus.poll(10 * kMs);
  EXPECT_EQ(tester.last_response(), (std::vector<std::uint8_t>{0x7F, 0x19, 0x12}));
  const std::vector<std::uint8_t> short_req{0x19, 0x02};
  tester.request(short_req, 10 * kMs);
  bus.poll(15 * kMs);
  EXPECT_EQ(tester.last_response(), (std::vector<std::uint8_t>{0x7F, 0x19, 0x13}));
  EXPECT_EQ(tester.counters().negative_responses, 3U);
}

TEST(Diag, StatusMaskFiltersRecords) {
  InProcessBus bus;
  Ecu ecu(bus, EcuConfig{});
  Tester tester(bus);
  const std::vector<std::uint8_t> confirmed_only{0x19, 0x02, 0x08};  // confirmedDTC
  tester.request(confirmed_only, 0);
  bus.poll(5 * kMs);
  ASSERT_TRUE(tester.last_report().has_value());
  EXPECT_TRUE(tester.last_report()->records.empty());
}

TEST(Diag, NewRequestAbandonsAResponseInProgress) {
  InProcessBus bus;
  Ecu ecu(bus, EcuConfig{});
  Tester tester(bus, 50 * kMs);
  // Drop every tester flow control so the ECU's multi-frame response stalls.
  bus.set_fault_hook([](NodeId, const CanFrame& f, Nanos) {
    FrameFault ff;
    ff.drop = f.id == kUdsRequestId && (f.data[0] >> 4) == 3;
    return ff;
  });
  tester.poll(0);
  bus.poll(5 * kMs);
  EXPECT_TRUE(ecu.isotp().sending());
  tester.poll(20 * kMs);  // next poll: the ECU abandons the old response and starts a new one
  bus.poll(25 * kMs);
  EXPECT_EQ(ecu.diag_requests(), 2U);
  EXPECT_EQ(tester.counters().missed_responses, 1U);
}
