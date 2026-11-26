#include <gtest/gtest.h>

#include <fstream>
#include <sstream>

#include "sil/ini.hpp"
#include "sil/scenario.hpp"

using namespace sil;

TEST(Ini, ParsesSectionsKeysAndComments) {
  const auto s = parse_ini(
      "# header\n[a]\nx = 1\ny=two words  # trailing\n; also a comment\n\n[b.c]\nz = 0x7F0\n[a]\nw = 3\n");
  ASSERT_EQ(s.size(), 2U);
  EXPECT_EQ(s[0].name, "a");
  ASSERT_EQ(s[0].items.size(), 3U);  // the second [a] merges into the first
  EXPECT_EQ(s[0].items[1], (std::pair<std::string, std::string>{"y", "two words"}));
  EXPECT_EQ(s[0].items[2].first, "w");
  EXPECT_EQ(s[1].name, "b.c");
  EXPECT_EQ(s[1].items[0].second, "0x7F0");
}

TEST(Ini, HashInsideAValueWithoutLeadingSpaceIsKept) {
  const auto s = parse_ini("[a]\nk = a#b\n");
  EXPECT_EQ(s[0].items[0].second, "a#b");
}

TEST(Ini, RejectsMalformedInputWithTheLineNumber) {
  EXPECT_THROW(parse_ini("k = 1\n"), std::runtime_error);        // outside a section
  EXPECT_THROW(parse_ini("[a\n"), std::runtime_error);           // unterminated
  EXPECT_THROW(parse_ini("[a]\njunk\n"), std::runtime_error);    // no '='
  EXPECT_THROW(parse_ini("[a]\nk=1\nk=2\n"), std::runtime_error);  // duplicate key
  try {
    parse_ini("[a]\nk=1\n\nbad line\n");
    FAIL();
  } catch (const std::runtime_error& e) {
    EXPECT_NE(std::string(e.what()).find("line 4"), std::string::npos);
  }
}

TEST(Scenario, ParsesEveryFaultSection) {
  const auto c = parse_scenario(
      "[scenario]\nseed = 7\nduration_s = 30\n[ecu]\nsetpoint_c = 45\n[diag]\npoll_period_ms = 50\n"
      "[clock]\ndrift_ppm = -25.5\noffset_ns = -1000\n"
      "[fault.sensor_stuck]\nstart_s = 5\n"
      "[fault.bus_off]\nnode = plant\nstart_s = 6\nend_s = 7\n"
      "[fault.frame_loss]\nids = 0x80, 144\nprob = 0.25\nburst = 3\nstart_s = 1\n"
      "[fault.latency_spike]\ntask = ecu_100hz\nextra_us = 800\nevery = 4\n",
      "t");
  EXPECT_EQ(c.name, "t");
  EXPECT_EQ(c.seed, 7U);
  EXPECT_EQ(c.setpoint_c, 45.0);
  EXPECT_EQ(c.poll_period_ms, 50.0);
  EXPECT_EQ(c.clock_drift_ppm, -25.5);
  EXPECT_EQ(c.clock_offset_ns, -1000);
  EXPECT_TRUE(c.sensor_stuck.active_at(5.0));
  EXPECT_FALSE(c.sensor_stuck.active_at(4.99));
  EXPECT_TRUE(c.sensor_stuck.active_at(1e6));  // no end
  EXPECT_EQ(c.bus_off.node, "plant");
  EXPECT_FALSE(c.bus_off.active_at(7.0));  // end is exclusive
  EXPECT_EQ(c.frame_loss.ids, (std::vector<std::uint32_t>{0x80, 144}));
  EXPECT_EQ(c.frame_loss.burst, 3U);
  EXPECT_EQ(c.latency_spike.task, "ecu_100hz");
  EXPECT_EQ(c.latency_spike.every, 4U);
}

TEST(Scenario, TyposAndBadValuesAreErrors) {
  EXPECT_THROW(parse_scenario("[scenario]\nsed = 1\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[fault.sensor_stuk]\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[fault.frame_loss]\nprob = 1.5\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[fault.frame_loss]\nids = 0x800\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[fault.bus_off]\nnode = harness\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[scenario]\nduration_s = abc\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[scenario]\nduration_s = 0\n", "t"), std::runtime_error);
  EXPECT_THROW(parse_scenario("[scenario]\nseed = -1\n", "t"), std::runtime_error);
}

TEST(Scenario, EveryShippedScenarioFileParses) {
  for (const char* n : {"nominal", "sensor_stuck", "bus_off", "frame_loss", "clock_drift", "latency_spike",
                        "setpoint_unreachable"}) {
    std::ifstream in(std::string(SIL_SCENARIO_DIR) + "/" + n + ".ini");
    ASSERT_TRUE(in.good()) << n;
    std::stringstream ss;
    ss << in.rdbuf();
    EXPECT_NO_THROW(parse_scenario(ss.str(), n)) << n;
  }
}

TEST(Scenario, JsonEscapesAndEchoesParameters) {
  EXPECT_EQ(json_escape("a\"b\\c\n"), "a\\\"b\\\\c\\n");
  const auto c = parse_scenario("[fault.bus_off]\nstart_s = 2\n", "x");
  const std::string j = scenario_to_json(c);
  EXPECT_NE(j.find("\"bus_off\": {\"node\": \"ecu\""), std::string::npos);
  EXPECT_NE(j.find("\"sensor_stuck\": null"), std::string::npos);
}
