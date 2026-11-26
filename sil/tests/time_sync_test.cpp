#include <gtest/gtest.h>

#include <cmath>

#include "sil/generated/messages.hpp"
#include "sil/in_process_bus.hpp"
#include "sil/time_sync.hpp"

using namespace sil;

namespace {
constexpr Nanos kUs = 1'000;
constexpr Nanos kMs = 1'000'000;

struct Rig {
  InProcessBus bus;
  EcuClock clock;
  NodeId master_node, slave_node;
  std::unique_ptr<PtpMaster> master;
  std::unique_ptr<PtpSlave> slave;
  std::vector<std::pair<Nanos, Nanos>> estimates;  // (estimate, true offset before correction)
  std::vector<std::uint32_t> dropped;

  Rig(std::int64_t drift_ppb, Nanos offset, int gain_permille = 1000) : clock(drift_ppb, offset) {
    master_node = bus.attach("master", [this](const CanFrame& f, Nanos t) { master->on_frame(f, t); });
    slave_node = bus.attach("ecu", [this](const CanFrame& f, Nanos t) { slave->on_frame(f, t); });
    master = std::make_unique<PtpMaster>(bus, master_node);
    slave = std::make_unique<PtpSlave>(bus, slave_node, clock, gain_permille, [this](Nanos, Nanos e, Nanos o) {
      estimates.emplace_back(e, o);
    });
  }
  void exchange(Nanos at) {
    bus.poll(at);
    master->send_sync(at);
    bus.poll(at + 5 * kMs);
  }
};
}  // namespace

TEST(TimeSync, QuietBusEstimateIsOffByHalfTheInterframeGap) {
  Rig r(0, 5 * kMs);
  r.exchange(10 * kMs);
  ASSERT_EQ(r.estimates.size(), 1U);
  // Idle bus: SYNC takes one frame time; the reply starts after the 3-bit interframe space
  // (6 us at 500 kbit/s), so the return path is 6 us longer and the estimate is 3 us low.
  EXPECT_EQ(r.estimates[0].second, 5 * kMs);
  EXPECT_EQ(r.estimates[0].first, 5 * kMs - 3 * kUs);
  EXPECT_EQ(r.clock.true_offset(20 * kMs), 3 * kUs);  // residual after the full step
}

TEST(TimeSync, NegativeOffsetsSurviveTheSigned56BitEncoding) {
  Rig r(0, -50 * kMs);  // the ECU clock reads negative at 10 ms
  r.exchange(10 * kMs);
  ASSERT_EQ(r.estimates.size(), 1U);
  EXPECT_NEAR(static_cast<double>(r.estimates[0].first), -50e6, 4e3);
  EXPECT_LT(std::abs(r.clock.true_offset(20 * kMs)), 5 * kUs);
}

TEST(TimeSync, LostDelayResponseCostsOneEstimateAndNeverPairsWrongTimestamps) {
  Rig r(0, 2 * kMs);
  int resp = 0;
  r.bus.set_fault_hook([&](NodeId, const CanFrame& f, Nanos) {
    FrameFault ff;
    ff.drop = f.id == dbc::PtpDelayResp::kId && ++resp == 1;
    return ff;
  });
  r.exchange(10 * kMs);
  EXPECT_TRUE(r.estimates.empty());
  r.exchange(110 * kMs);
  ASSERT_EQ(r.estimates.size(), 1U);
  EXPECT_NEAR(static_cast<double>(r.estimates[0].first), 2e6, 4e3);  // the second exchange, uncorrupted
  EXPECT_EQ(r.slave->counters().exchanges_abandoned, 1U);
}

TEST(TimeSync, LostDelayRequestIsRecoveredByTheNextExchange) {
  Rig r(0, -1 * kMs);
  int req = 0;
  r.bus.set_fault_hook([&](NodeId, const CanFrame& f, Nanos) {
    FrameFault ff;
    ff.drop = f.id == dbc::PtpDelayReq::kId && ++req == 1;
    return ff;
  });
  r.exchange(10 * kMs);
  r.exchange(110 * kMs);
  ASSERT_EQ(r.estimates.size(), 1U);
  EXPECT_NEAR(static_cast<double>(r.estimates[0].first), -1e6, 4e3);
}

TEST(TimeSync, ResponseFromAnOlderExchangeIsIgnored) {
  Rig r(0, 3 * kMs);
  r.exchange(10 * kMs);  // exchange 0 completes, clock corrected
  const Nanos after = r.clock.true_offset(50 * kMs);
  // A DELAY_RESP with an old sequence number and a wild t4 arrives late.
  dbc::PtpDelayResp stale;
  stale.resp_t4_ns = 999 * kMs;
  stale.resp_seq = 0;  // the exchange that was already used
  const NodeId injector = r.bus.attach("inj", nullptr);
  r.bus.transmit(injector, make_frame(dbc::PtpDelayResp::kId, stale.pack()), 20 * kMs);
  r.bus.poll(30 * kMs);
  EXPECT_EQ(r.slave->counters().stale_responses_ignored, 1U);
  EXPECT_EQ(r.estimates.size(), 1U);
  EXPECT_EQ(r.clock.true_offset(50 * kMs), after);
}

TEST(TimeSync, ServoGainScalesTheStep) {
  Rig r(0, 4 * kMs, 500);
  r.exchange(10 * kMs);
  EXPECT_NEAR(static_cast<double>(r.clock.true_offset(20 * kMs)), 2e6, 4e3);  // half of 4 ms left
  r.exchange(110 * kMs);
  EXPECT_NEAR(static_cast<double>(r.clock.true_offset(120 * kMs)), 1e6, 4e3);
}

TEST(TimeSync, DriftIsHeldToDriftTimesPeriodBetweenExchanges) {
  Rig r(100'000, 7 * kMs);  // 100 ppm fast
  Nanos worst = 0;
  for (int i = 0; i < 20; ++i) {
    r.exchange(10 * kMs + i * 100 * kMs);
    if (i > 0) {
      // true offset just before the next correction: drift over one period plus the estimate bias
      worst = std::max(worst, std::abs(r.estimates.back().second));
    }
  }
  EXPECT_EQ(r.estimates.size(), 20U);
  EXPECT_GT(worst, 9 * kUs);   // about 100 ppm * 100 ms = 10 us accumulates
  EXPECT_LT(worst, 20 * kUs);
}

TEST(EcuClock, ArithmeticIsExactIntegerMath) {
  EcuClock c(100'000, 5 * kMs);
  EXPECT_EQ(c.raw(0), 5 * kMs);
  EXPECT_EQ(c.raw(1'000'000'000), 1'000'000'000 + 100'000 + 5 * kMs);
  c.adjust(-5 * kMs);
  EXPECT_EQ(c.true_offset(1'000'000'000), 100'000);
  EXPECT_EQ(c.scale_period(10 * kMs), 9'999'000);
  EXPECT_EQ(EcuClock(-100'000, 0).scale_period(10 * kMs), 10'001'000);
  EXPECT_EQ(EcuClock(0, 0).scale_period(10 * kMs), 10 * kMs);
}
