#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "sil/generated/messages.hpp"
#include "sil/simulation.hpp"

using namespace sil;

namespace {
struct Line {
  double t;  // seconds since sim start
  std::uint32_t id;
  std::vector<std::uint8_t> data;
};

std::vector<Line> parse_log(const std::string& text) {
  std::vector<Line> out;
  std::istringstream in(text);
  std::string l;
  while (std::getline(in, l)) {
    const auto close = l.find(')');
    Line x;
    x.t = std::strtod(l.substr(1, close - 1).c_str(), nullptr) - 1700000000.0;
    const auto hash = l.find('#');
    const auto sp = l.rfind(' ', hash);
    x.id = static_cast<std::uint32_t>(std::stoul(l.substr(sp + 1, hash - sp - 1), nullptr, 16));
    for (std::size_t i = hash + 1; i + 2 <= l.size(); i += 2) {
      x.data.push_back(static_cast<std::uint8_t>(std::stoul(l.substr(i, 2), nullptr, 16)));
    }
    out.push_back(std::move(x));
  }
  return out;
}

struct Event {
  double t;
  dbc::HarnessEventEventCode code;
  std::int64_t arg;
};
std::vector<Event> events(const std::vector<Line>& log, bool keep_sync = false) {
  std::vector<Event> out;
  for (const auto& l : log) {
    if (l.id != dbc::HarnessEvent::kId) continue;
    const auto m = dbc::HarnessEvent::unpack(l.data);
    if (!keep_sync && m->event_code >= 32) continue;  // time-sync bookkeeping
    out.push_back({l.t, static_cast<dbc::HarnessEventEventCode>(m->event_code), m->event_arg});
  }
  return out;
}

struct Scn {
  std::ostringstream log;
  std::unique_ptr<Simulation> sim;
  Scn(const std::string& ini, double duration) {
    ScenarioConfig c = parse_scenario(ini, "t");
    c.duration_s = duration;
    sim = std::make_unique<Simulation>(c, RunMode::Deterministic, log);
    sim->run();
  }
  std::vector<Line> lines() const { return parse_log(log.str()); }
};

const char* kBase = "[scenario]\nseed = 3\n";
}  // namespace

TEST(Simulation, TwoDeterministicRunsAreByteIdenticalAndTheSeedMatters) {
  const std::string ini = std::string(kBase) +
      "[fault.frame_loss]\nids = 0x080, 0x100\nprob = 0.2\nburst = 2\nstart_s = 1\n"
      "[fault.sensor_stuck]\nstart_s = 4\n[clock]\ndrift_ppm = 50\noffset_ns = 1000\n";
  Scn a(ini, 8), b(ini, 8);
  EXPECT_EQ(a.log.str(), b.log.str());
  EXPECT_EQ(a.sim->report().trace_hash, b.sim->report().trace_hash);
  EXPECT_GT(a.log.str().size(), 100'000U);
  Scn c(ini + "[scenario]\n", 8);  // same seed again: duplicate section merges, no change
  EXPECT_EQ(a.log.str(), c.log.str());
  std::string other = ini;
  other.replace(other.find("seed = 3"), 8, "seed = 4");
  Scn d(other, 8);
  EXPECT_NE(a.log.str(), d.log.str());  // noise and drops depend on the seed
}

TEST(Simulation, LogsGroundTruthEventsAndNeverDropsThem) {
  Scn r(std::string(kBase) +
            "[fault.frame_loss]\nids = 0x080, 0x7F0\nprob = 1.0\nstart_s = 1\nend_s = 2\n",  // even if listed
        4);
  const auto ev = events(r.lines());
  std::vector<dbc::HarnessEventEventCode> codes;
  for (const auto& e : ev) codes.push_back(e.code);
  using C = dbc::HarnessEventEventCode;
  EXPECT_EQ(codes, (std::vector<C>{C::ScenarioStart, C::FrameLossStart, C::FrameLossEnd, C::ScenarioEnd}));
  EXPECT_NEAR(ev[1].t, 1.0, 0.002);
  EXPECT_NEAR(ev[2].t, 2.0, 0.002);
  EXPECT_EQ(ev[1].arg, 1'000'000);  // probability in ppm
  // With probability 1 every sensor frame in the window is lost.
  int in_window = 0, outside = 0;
  for (const auto& l : r.lines()) {
    if (l.id != dbc::PlantSensor::kId) continue;
    (l.t > 1.01 && l.t < 1.99 ? in_window : outside)++;
  }
  EXPECT_EQ(in_window, 0);
  EXPECT_GT(outside, 2500);
  EXPECT_GT(r.sim->report().frames_dropped_by_fault, 900U);
}

TEST(Simulation, FrameLossBurstsDropConsecutiveFrames) {
  Scn r(std::string(kBase) + "[fault.frame_loss]\nids = 0x080\nprob = 0.05\nburst = 4\nstart_s = 0\n", 6);
  std::vector<std::uint64_t> seqs;
  for (const auto& l : r.lines()) {
    if (l.id == dbc::PlantSensor::kId) seqs.push_back(dbc::PlantSensor::unpack(l.data)->sensor_seq);
  }
  std::uint64_t longest = 0;
  for (std::size_t i = 1; i < seqs.size(); ++i) longest = std::max(longest, ((seqs[i] - seqs[i - 1]) & 0xFF) - 1);
  EXPECT_GE(longest, 4U);  // a burst of 4 (or two bursts back to back)
  EXPECT_LE(longest, 12U);
}

TEST(Simulation, StuckSensorBecomesAConfirmedDtcVisibleToTheTester) {
  Scn r(std::string(kBase) + "[fault.sensor_stuck]\nstart_s = 25\n", 26);
  const auto ev = events(r.lines());
  double stuck_t = -1;
  for (const auto& e : ev) {
    if (e.code == dbc::HarnessEventEventCode::SensorStuckStart) stuck_t = e.t;
  }
  EXPECT_NEAR(stuck_t, 25.0, 0.002);
  const auto& rep = r.sim->tester().last_report();
  ASSERT_TRUE(rep.has_value());
  bool found = false;
  for (const auto& rec : rep->records) {
    if (rec.dtc == 0x011629U) {
      found = true;
      EXPECT_EQ(rec.status & 0x0F, 0x0B);
    }
  }
  EXPECT_TRUE(found);
}

TEST(Simulation, BusOffSilencesTheEcuForTheWindowAndItRecoversAfter) {
  Scn r(std::string(kBase) + "[fault.bus_off]\nnode = ecu\nstart_s = 2\nend_s = 3\n", 5);
  int in_window = 0, before = 0, after = 0;
  for (const auto& l : r.lines()) {
    if (l.id != dbc::ValveCmd::kId) continue;
    if (l.t > 2.05 && l.t < 3.0) ++in_window;
    else if (l.t > 1.0 && l.t < 1.95) ++before;
    else if (l.t > 3.2) ++after;
  }
  EXPECT_EQ(in_window, 0);
  EXPECT_GT(before, 900);
  EXPECT_GT(after, 1700);
  const auto ev = events(r.lines());
  int starts = 0;
  for (const auto& e : ev) {
    if (e.code == dbc::HarnessEventEventCode::BusOffStart) {
      ++starts;
      EXPECT_EQ(e.arg, 1);  // node index of the ECU
    }
  }
  EXPECT_EQ(starts, 1);
  bool went_bus_off = false;
  for (const auto& t : r.sim->bus().confinement(r.sim->ecu().node()).transitions()) {
    went_bus_off |= t.to == NodeState::BusOff;
  }
  EXPECT_TRUE(went_bus_off);
}

TEST(Simulation, LatencySpikeCausesDeadlineMissesOnlyInTheTargetedTask) {
  Scn quiet(kBase, 5);
  for (const auto& t : quiet.sim->report().tasks) EXPECT_EQ(t.deadline_misses, 0U) << t.name;
  Scn spike(std::string(kBase) + "[fault.latency_spike]\ntask = ecu_1k\nextra_us = 1500\nevery = 10\nstart_s = 1\nend_s = 3\n", 5);
  std::uint64_t misses = 0;
  for (const auto& t : spike.sim->report().tasks) {
    if (t.name == "ecu_1k") misses = t.deadline_misses;
  }
  EXPECT_GE(misses, 150U);  // 200 spiked jobs over 2 s, each overruns
  const auto ev = events(spike.lines());
  EXPECT_EQ(ev[1].code, dbc::HarnessEventEventCode::LatencySpikeStart);
  EXPECT_EQ(ev[1].arg, 1500);
}

TEST(Simulation, EcuDriftStretchesItsTaskPeriodsAndIsLoggedAsGroundTruth) {
  Scn r(std::string(kBase) + "[clock]\ndrift_ppm = 100\noffset_ns = -2500000\n", 3);
  for (const auto& t : r.sim->report().tasks) {
    if (t.name == "ecu_100hz") {
      EXPECT_EQ(t.period_ns, 9'999'000);
    }  // 10 ms / (1 + 100e-6), rounded
    if (t.name == "plant_1k") {
      EXPECT_EQ(t.period_ns, 1'000'000);
    }
  }
  const auto ev = events(r.lines());
  ASSERT_GE(ev.size(), 3U);
  EXPECT_EQ(ev[1].code, dbc::HarnessEventEventCode::ClockFaultStart);
  EXPECT_EQ(ev[1].arg, 100'000);  // ppb
  EXPECT_EQ(ev[2].code, dbc::HarnessEventEventCode::ClockInitialOffset);
  EXPECT_EQ(ev[2].arg, -2'500'000);
}

TEST(Simulation, UnknownLatencyTaskIsRejected) {
  std::ostringstream log;
  ScenarioConfig c = parse_scenario("[fault.latency_spike]\ntask = nope\nextra_us = 1\n", "t");
  EXPECT_THROW(Simulation(c, RunMode::Deterministic, log), std::runtime_error);
}

TEST(Simulation, NominalReachesTheSetpointWithNoFaultsAndAnsweredPolls) {
  Scn r(kBase, 40);
  EXPECT_NEAR(r.sim->plant().fluid_c(), 50.0, 0.3);
  EXPECT_EQ(r.sim->ecu().fault_flags(), 0U);
  const auto c = r.sim->tester().counters();
  EXPECT_EQ(c.missed_responses, 0U);
  EXPECT_EQ(c.positive_responses, c.requests_sent);
}

TEST(Simulation, TimeSyncPullsADriftingOffsetClockInAndLogsTheEvidence) {
  Scn r(std::string(kBase) + "[clock]\ndrift_ppm = 100\noffset_ns = 5000000\n", 10);
  using C = dbc::HarnessEventEventCode;
  std::vector<Event> truth, est, at_est;
  for (const auto& e : events(r.lines(), true)) {
    if (e.code == C::TrueClockOffset) truth.push_back(e);
    if (e.code == C::SyncEstimate) est.push_back(e);
    if (e.code == C::TrueClockOffsetAtEstimate) at_est.push_back(e);
  }
  ASSERT_GE(truth.size(), 95U);
  EXPECT_NEAR(static_cast<double>(truth[0].arg), 5'000'500, 10);  // before the first exchange: the initial offset plus 5 ms of drift
  ASSERT_EQ(est.size(), at_est.size());
  EXPECT_GE(est.size(), 95U);
  EXPECT_NEAR(static_cast<double>(est[0].arg), 5e6, 2e5);  // the first estimate is within 0.2 ms
  // Once converged the error is drift over one period (10 us) plus the estimate bias, which comes
  // from queueing: a frame already on the wire delays SYNC by up to one frame time (264 us),
  // which biases the estimate by half of that, 132 us.
  for (std::size_t i = 3; i < truth.size(); ++i) EXPECT_LT(std::abs(truth[i].arg), 150'000) << i;
  EXPECT_EQ(r.sim->ptp_master().counters().syncs_sent, truth.size());
  EXPECT_EQ(r.sim->ptp_slave().counters().exchanges_abandoned, 0U);
}

TEST(Simulation, SyncCanBeDisabledAndThenTheOffsetJustDrifts) {
  Scn r(std::string(kBase) + "[clock]\ndrift_ppm = 100\noffset_ns = 1000\n[sync]\nperiod_ms = 0\n", 5);
  for (const auto& e : events(r.lines(), true)) EXPECT_LT(static_cast<int>(e.code), 32);
  EXPECT_NEAR(static_cast<double>(r.sim->ecu_clock().true_offset(5'000'000'000)), 1000 + 500'000, 1);
}

TEST(Simulation, LostSyncFramesDoNotBreakExchanges) {
  Scn r(std::string(kBase) + "[fault.frame_loss]\nids = 0x7A0, 0x7A1, 0x7A2\nprob = 0.3\nstart_s = 0\n"
        "[clock]\ndrift_ppm = 20\noffset_ns = 2000000\n", 20);
  const auto& s = r.sim->ptp_slave().counters();
  EXPECT_GT(s.estimates, 70U);
  EXPECT_LT(s.estimates, 180U);  // some exchanges lost, not all
  using C = dbc::HarnessEventEventCode;
  std::vector<Event> est, at_est;
  for (const auto& e : events(r.lines(), true)) {
    if (e.code == C::SyncEstimate) est.push_back(e);
    if (e.code == C::TrueClockOffsetAtEstimate) at_est.push_back(e);
  }
  ASSERT_EQ(est.size(), at_est.size());
  for (std::size_t i = 0; i < est.size(); ++i) {
    // Every estimate is of its own exchange: it matches the true offset to within the queueing bias (half a frame time).
    EXPECT_LT(std::abs(est[i].arg - at_est[i].arg), 150'000) << i;
  }
}
