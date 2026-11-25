#include <gtest/gtest.h>

#include <vector>

#include "sil/in_process_bus.hpp"

using namespace sil;

namespace {

constexpr Nanos kUs = 1'000;
constexpr Nanos kMs = 1'000'000;
// dlc 8 at 500 kbit/s: 132 bits (worst-case stuffing) = 264 us, then 3 bits (6 us) of interframe space.
constexpr Nanos kFrame8 = 264 * kUs;
constexpr Nanos kGap = 6 * kUs;

CanFrame frame(std::uint32_t id, std::uint8_t dlc = 8, std::uint8_t fill = 0) {
  CanFrame f;
  f.id = id;
  f.dlc = dlc;
  f.data.fill(fill);
  return f;
}

struct Rx {
  std::uint32_t id;
  Nanos at;
};

struct Fixture {
  InProcessBus bus;
  std::vector<Rx> seen;  // everything delivered anywhere, in order
  NodeId a, b, c;
  Fixture() {
    bus.add_tap([this](const CanFrame& f, Nanos t) { seen.push_back({f.id, t}); });
    a = bus.attach("a", nullptr);
    b = bus.attach("b", nullptr);
    c = bus.attach("c", nullptr);
  }
};

}  // namespace

TEST(InProcessBus, FrameLengthFormula) {
  EXPECT_EQ(InProcessBus::frame_bits(0), 44U + 8U);   // floor(33 / 4) = 8 stuff bits
  EXPECT_EQ(InProcessBus::frame_bits(8), 132U);       // 64 + 44 + floor(97 / 4)
  InProcessBus bus;
  EXPECT_EQ(bus.frame_time_ns(8), kFrame8);
  InProcessBus fast(InProcessBusConfig{1'000'000});
  EXPECT_EQ(fast.frame_time_ns(8), 132 * kUs);
}

TEST(InProcessBus, DeliversAtEndOfFrameToOthersOnly) {
  InProcessBus bus;
  std::vector<std::pair<int, Nanos>> got;
  const NodeId a = bus.attach("a", [&](const CanFrame&, Nanos t) { got.push_back({0, t}); });
  bus.attach("b", [&](const CanFrame&, Nanos t) { got.push_back({1, t}); });
  bus.attach("c", [&](const CanFrame&, Nanos t) { got.push_back({2, t}); });
  ASSERT_TRUE(bus.transmit(a, frame(0x100), 10 * kUs));
  bus.poll(10 * kUs + kFrame8 - 1);
  EXPECT_TRUE(got.empty());
  bus.poll(10 * kUs + kFrame8);
  ASSERT_EQ(got.size(), 2U);  // sender does not hear itself
  EXPECT_EQ(got[0], (std::pair<int, Nanos>{1, 10 * kUs + kFrame8}));
  EXPECT_EQ(got[1], (std::pair<int, Nanos>{2, 10 * kUs + kFrame8}));
}

TEST(InProcessBus, LowestIdWinsSimultaneousArbitrationAndFramesAreBackToBack) {
  Fixture f;
  f.bus.transmit(f.a, frame(0x300), 0);
  f.bus.transmit(f.b, frame(0x100), 0);
  f.bus.transmit(f.c, frame(0x200), 0);
  f.bus.poll(kMs);
  ASSERT_EQ(f.seen.size(), 3U);
  EXPECT_EQ(f.seen[0].id, 0x100U);
  EXPECT_EQ(f.seen[0].at, kFrame8);
  EXPECT_EQ(f.seen[1].id, 0x200U);
  EXPECT_EQ(f.seen[1].at, kFrame8 + kGap + kFrame8);
  EXPECT_EQ(f.seen[2].id, 0x300U);
  EXPECT_EQ(f.seen[2].at, 2 * (kFrame8 + kGap) + kFrame8);
}

TEST(InProcessBus, FrameOnTheWireIsNotPreemptedAndWaitersArbitrateAtTheEnd) {
  Fixture f;
  f.bus.transmit(f.a, frame(0x300), 0);   // alone: starts at once
  f.bus.transmit(f.b, frame(0x100), 100 * kUs);
  f.bus.transmit(f.c, frame(0x200), 150 * kUs);
  f.bus.poll(2 * kMs);
  ASSERT_EQ(f.seen.size(), 3U);
  EXPECT_EQ(f.seen[0].id, 0x300U);
  EXPECT_EQ(f.seen[1].id, 0x100U);
  EXPECT_EQ(f.seen[2].id, 0x200U);
  EXPECT_EQ(f.seen[1].at, kFrame8 + kGap + kFrame8);
}

TEST(InProcessBus, EqualIdsAreOrderedByQueueingOrder) {
  Fixture f;
  f.bus.transmit(f.b, frame(0x123, 1, 0xB), 0);
  f.bus.transmit(f.a, frame(0x123, 1, 0xA), 0);
  std::vector<std::uint8_t> first_bytes;
  f.bus.add_tap([&](const CanFrame& fr, Nanos) { first_bytes.push_back(fr.data[0]); });
  f.bus.poll(kMs);
  EXPECT_EQ(first_bytes, (std::vector<std::uint8_t>{0xB, 0xA}));
}

TEST(InProcessBus, OneNodesQueueSendsLowestIdFirst) {
  Fixture f;
  f.bus.transmit(f.a, frame(0x400), 0);
  f.bus.transmit(f.a, frame(0x050), 0);
  f.bus.poll(kMs);
  EXPECT_EQ(f.seen[0].id, 0x050U);
  EXPECT_EQ(f.seen[1].id, 0x400U);
}

TEST(InProcessBus, HandlerReplyJoinsTheNextArbitration) {
  InProcessBus bus;
  std::vector<Rx> a_rx;
  const NodeId a = bus.attach("a", [&](const CanFrame& f, Nanos t) { a_rx.push_back({f.id, t}); });
  NodeId b = 0;
  b = bus.attach("b", [&](const CanFrame& f, Nanos t) {
    if (f.id == 0x100) bus.transmit(b, frame(0x101), t);
  });
  bus.transmit(a, frame(0x100), 0);
  bus.poll(2 * kMs);
  ASSERT_EQ(a_rx.size(), 1U);
  EXPECT_EQ(a_rx[0].id, 0x101U);
  EXPECT_EQ(a_rx[0].at, kFrame8 + kGap + kFrame8);  // reply waits for the interframe space
}

TEST(InProcessBus, RejectsBadFramesAndTimeTravel) {
  InProcessBus bus;
  const NodeId a = bus.attach("a", nullptr);
  CanFrame bad;
  bad.id = 0x800;
  EXPECT_THROW(bus.transmit(a, bad, 0), std::invalid_argument);
  bus.poll(100);
  EXPECT_THROW(bus.poll(50), std::logic_error);
}

TEST(InProcessBus, SuccessfulFramesLeaveCountersAtZero) {
  Fixture f;
  for (int i = 0; i < 5; ++i) f.bus.transmit(f.a, frame(0x100), i * kMs);
  f.bus.poll(10 * kMs);
  EXPECT_EQ(f.bus.confinement(f.a).tec(), 0);
  EXPECT_EQ(f.bus.confinement(f.b).rec(), 0);
}

// ---- bus-off and recovery -------------------------------------------------

TEST(InProcessBus, PersistentTxErrorsTakeANodeBusOffAfter32Attempts) {
  Fixture f;
  f.bus.force_tx_errors(f.a, InProcessBus::kForever);
  ASSERT_TRUE(f.bus.transmit(f.a, frame(0x100), 0));
  Nanos t = 0;
  while (f.bus.confinement(f.a).state() != NodeState::BusOff) {
    f.bus.poll(t += kUs);
    ASSERT_LT(t, 50 * kMs);
  }
  EXPECT_EQ(f.bus.attempts(f.a), 32U);
  EXPECT_EQ(f.bus.confinement(f.a).tec(), 256);
  EXPECT_EQ(f.bus.confinement(f.b).rec(), 32);  // every attempt was an rx error for the others
  EXPECT_TRUE(f.seen.empty());                   // nothing was ever delivered
  EXPECT_FALSE(f.bus.transmit(f.a, frame(0x100), t));
}

TEST(InProcessBus, RecoveryBoundaryIsExact) {
  Fixture f;
  f.bus.force_tx_errors(f.a, InProcessBus::kForever);
  f.bus.transmit(f.a, frame(0x100), 0);
  // Stop right when it goes bus-off: step the bus until the state flips.
  Nanos t = 0;
  while (f.bus.confinement(f.a).state() != NodeState::BusOff) {
    t += kUs;
    f.bus.poll(t);
    ASSERT_LT(t, 100 * kMs);
  }
  const Nanos off = *f.bus.bus_off_since(f.a);
  const Nanos recover_at = off + 2'816 * kUs;
  f.bus.force_tx_errors(f.a, 0);

  ASSERT_LE(t, recover_at - 1);
  EXPECT_FALSE(f.bus.transmit(f.a, frame(0x100), recover_at - 1));
  EXPECT_EQ(f.bus.confinement(f.a).state(), NodeState::BusOff);
  EXPECT_TRUE(f.bus.transmit(f.a, frame(0x100), recover_at));
  EXPECT_EQ(f.bus.confinement(f.a).state(), NodeState::ErrorActive);
  EXPECT_EQ(f.bus.confinement(f.a).tec(), 0);
  EXPECT_FALSE(f.bus.bus_off_since(f.a).has_value());
  f.bus.poll(recover_at + 10 * kMs);
  ASSERT_EQ(f.seen.size(), 1U);  // the pre-bus-off frame was flushed; only the new one went out
  EXPECT_EQ(f.seen[0].at, recover_at + kFrame8);
}

TEST(InProcessBus, BusOffNodeHearsNothing) {
  Fixture f;
  std::vector<Nanos> c_rx;
  const NodeId d = f.bus.attach("d", [&](const CanFrame&, Nanos t) { c_rx.push_back(t); });
  f.bus.force_tx_errors(d, InProcessBus::kForever);
  f.bus.transmit(d, frame(0x100), 0);
  Nanos t = 0;
  while (f.bus.confinement(d).state() != NodeState::BusOff) f.bus.poll(t += kUs);
  c_rx.clear();
  f.bus.transmit(f.a, frame(0x200), t);
  f.bus.poll(t + kMs);  // well inside the 2.816 ms recovery window
  EXPECT_TRUE(c_rx.empty());
  EXPECT_EQ(f.seen.size(), 1U);
}

TEST(InProcessBus, PassiveNodeAddsSuspendTimeBeforeNextFrame) {
  Fixture f;
  f.bus.force_tx_errors(f.a, 16);  // TEC 128: error-passive, then the retry succeeds
  f.bus.transmit(f.a, frame(0x100), 0);
  f.bus.poll(20 * kMs);
  EXPECT_EQ(f.bus.confinement(f.a).transitions().size(), 2U);  // active->passive->active
  ASSERT_EQ(f.seen.size(), 1U);
  EXPECT_EQ(f.bus.attempts(f.a), 17U);
  // 15 active failures of (264 + 40 error frame + 6 gap) us, the 16th adds 16 us of suspend
  // (it leaves the sender passive), then the 17th attempt takes 264 us.
  EXPECT_EQ(f.seen[0].at, (15 * 310 + 304 + 22 + 264) * kUs);
}

// ---- fault-injection hooks ------------------------------------------------

TEST(InProcessBus, HookCanDropAFrameWithoutTouchingCounters) {
  Fixture f;
  f.bus.set_fault_hook([](NodeId, const CanFrame& fr, Nanos) {
    FrameFault ff;
    ff.drop = fr.id == 0x100;
    return ff;
  });
  f.bus.transmit(f.a, frame(0x100), 0);
  f.bus.transmit(f.a, frame(0x200), 0);
  f.bus.poll(kMs);
  ASSERT_EQ(f.seen.size(), 1U);
  EXPECT_EQ(f.seen[0].id, 0x200U);
  EXPECT_EQ(f.bus.confinement(f.a).tec(), 0);
}

TEST(InProcessBus, HookCanAddDeliveryLatencyWithoutHoldingTheBus) {
  Fixture f;
  f.bus.set_fault_hook([](NodeId, const CanFrame& fr, Nanos) {
    FrameFault ff;
    if (fr.id == 0x100) ff.extra_latency = kMs;
    return ff;
  });
  f.bus.transmit(f.a, frame(0x100), 0);
  f.bus.transmit(f.a, frame(0x200), 0);
  f.bus.poll(5 * kMs);
  ASSERT_EQ(f.seen.size(), 2U);
  EXPECT_EQ(f.seen[0].id, 0x200U);  // overtakes the delayed frame
  EXPECT_EQ(f.seen[0].at, kFrame8 + kGap + kFrame8);
  EXPECT_EQ(f.seen[1].id, 0x100U);
  EXPECT_EQ(f.seen[1].at, kFrame8 + kMs);
}

TEST(InProcessBus, HookTxErrorOnceIsRetransmittedAndCountersNet) {
  Fixture f;
  int calls = 0;
  f.bus.set_fault_hook([&](NodeId, const CanFrame&, Nanos) {
    FrameFault ff;
    ff.tx_error = calls++ == 0;
    return ff;
  });
  f.bus.transmit(f.a, frame(0x100), 0);
  f.bus.poll(5 * kMs);
  ASSERT_EQ(f.seen.size(), 1U);
  // 20-bit error frame (40 us), 3-bit gap, then the retry.
  EXPECT_EQ(f.seen[0].at, kFrame8 + 40 * kUs + kGap + kFrame8);
  EXPECT_EQ(f.bus.confinement(f.a).tec(), 7);  // +8 -1
  EXPECT_EQ(f.bus.confinement(f.b).rec(), 0);  // +1 -1
}
