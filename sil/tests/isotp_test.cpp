#include <gtest/gtest.h>

#include <array>
#include <deque>
#include <functional>
#include <vector>

#include "sil/isotp.hpp"

using namespace sil;

namespace {
constexpr Nanos kMs = 1'000'000;

std::vector<std::uint8_t> pattern(std::size_t n) {
  std::vector<std::uint8_t> v(n);
  for (std::size_t i = 0; i < n; ++i) v[i] = static_cast<std::uint8_t>((i * 7 + 3) & 0xFF);
  return v;
}

// Two endpoints joined by an ideal wire. `drop` lets a test lose chosen frames.
struct Pair {
  std::deque<CanFrame> to_a, to_b;
  std::vector<CanFrame> all;
  std::vector<std::vector<std::uint8_t>> got_a, got_b;
  std::function<bool(const CanFrame&)> drop = [](const CanFrame&) { return false; };
  IsoTpEndpoint a, b;

  static IsoTpEndpoint::Config cfg(std::uint32_t tx, std::uint32_t rx, std::uint8_t bs, std::uint8_t st) {
    IsoTpEndpoint::Config c;
    c.tx_id = tx;
    c.rx_id = rx;
    c.block_size = bs;
    c.st_min = st;
    return c;
  }
  Pair(std::uint8_t bs_a = 0, std::uint8_t st_a = 0, std::uint8_t bs_b = 0, std::uint8_t st_b = 0)
      : a(cfg(0x7E0, 0x7E8, bs_a, st_a),
          [this](const CanFrame& f, Nanos) { if (!drop(f)) { to_b.push_back(f); all.push_back(f); } },
          [this](std::span<const std::uint8_t> m, Nanos) { got_a.emplace_back(m.begin(), m.end()); }),
        b(cfg(0x7E8, 0x7E0, bs_b, st_b),
          [this](const CanFrame& f, Nanos) { if (!drop(f)) { to_a.push_back(f); all.push_back(f); } },
          [this](std::span<const std::uint8_t> m, Nanos) { got_b.emplace_back(m.begin(), m.end()); }) {}

  void settle(Nanos now) {
    while (!to_a.empty() || !to_b.empty()) {
      if (!to_b.empty()) { auto f = to_b.front(); to_b.pop_front(); b.on_frame(f, now); }
      if (!to_a.empty()) { auto f = to_a.front(); to_a.pop_front(); a.on_frame(f, now); }
    }
  }
};

CanFrame raw(std::uint32_t id, std::initializer_list<std::uint8_t> bytes) {
  const std::vector<std::uint8_t> v(bytes);
  return make_frame(id, v);
}
}  // namespace

TEST(IsoTp, SingleFrameIsPaddedToEightBytes) {
  Pair p;
  const std::vector<std::uint8_t> msg{0x19, 0x02, 0xFF};
  ASSERT_TRUE(p.a.send(msg, 0));
  ASSERT_EQ(p.all.size(), 1U);
  EXPECT_EQ(p.all[0].dlc, 8);
  const std::array<std::uint8_t, 8> want{0x03, 0x19, 0x02, 0xFF, 0, 0, 0, 0};
  EXPECT_EQ(p.all[0].data, want);
  p.settle(0);
  EXPECT_EQ(p.got_b.at(0), msg);
}

TEST(IsoTp, SevenBytesIsTheLargestSingleFrameAndEightNeedsFirstFrame) {
  Pair p;
  ASSERT_TRUE(p.a.send(pattern(7), 0));
  EXPECT_EQ(p.all.back().data[0], 0x07);
  p.settle(0);
  ASSERT_TRUE(p.a.send(pattern(8), 0));
  EXPECT_EQ(p.all.back().data[0], 0x10);  // FF, length 8
  EXPECT_EQ(p.all.back().data[1], 0x08);
}

TEST(IsoTp, MultiFrameRoundTripWithSequenceWrap) {
  Pair p;
  const auto msg = pattern(200);  // FF + 28 CFs: the sequence wraps twice
  ASSERT_TRUE(p.a.send(msg, 0));
  p.settle(0);
  ASSERT_EQ(p.got_b.size(), 1U);
  EXPECT_EQ(p.got_b[0], msg);
  EXPECT_EQ(p.all.size(), 1U + 1U + 28U);  // FF, FC, 28 CF
  // Sequence numbers of the CFs: 1..15, 0, 1..
  std::uint8_t want = 1;
  for (const auto& f : p.all) {
    if ((f.data[0] >> 4) != 2) continue;
    EXPECT_EQ(f.data[0] & 0xF, want);
    want = (want + 1) & 0xF;
  }
  EXPECT_FALSE(p.a.sending());
  EXPECT_TRUE(p.b.errors().empty());
}

TEST(IsoTp, LargestMessageFits) {
  Pair p;
  const auto msg = pattern(4095);
  ASSERT_TRUE(p.a.send(msg, 0));
  p.settle(0);
  ASSERT_EQ(p.got_b.size(), 1U);
  EXPECT_EQ(p.got_b[0], msg);
  EXPECT_FALSE(p.a.send(pattern(4096), 0));
  EXPECT_FALSE(p.a.send({}, 0));
}

TEST(IsoTp, BlockSizeMakesTheReceiverIssueFlowControlPerBlock) {
  Pair p(0, 0, /*bs_b=*/4, 0);
  const auto msg = pattern(6 + 7 * 10);  // 10 CFs: blocks of 4, 4, 2
  ASSERT_TRUE(p.a.send(msg, 0));
  p.settle(0);
  ASSERT_EQ(p.got_b.size(), 1U);
  EXPECT_EQ(p.got_b[0], msg);
  int fcs = 0;
  for (const auto& f : p.all) fcs += (f.data[0] >> 4) == 3;
  EXPECT_EQ(fcs, 3);  // after FF and after each full block
}

TEST(IsoTp, StMinSpacesConsecutiveFrames) {
  Pair p(0, 0, 0, /*st_b=*/5);  // receiver asks for 5 ms between CFs
  const auto msg = pattern(6 + 7 * 3);
  std::vector<Nanos> cf_times;
  // Re-wire a's sender to timestamp CFs (a is the sender).
  Nanos now = 0;
  ASSERT_TRUE(p.a.send(msg, now));
  p.settle(now);
  EXPECT_EQ(p.got_b.size(), 0U);  // first CF went out at FC time, the rest wait
  std::size_t cfs_seen = 0;
  for (const auto& f : p.all) cfs_seen += (f.data[0] >> 4) == 2;
  EXPECT_EQ(cfs_seen, 1U);
  for (now = 1 * kMs; now <= 20 * kMs; now += kMs) {
    p.a.tick(now);
    p.settle(now);
    std::size_t n = 0;
    for (const auto& f : p.all) n += (f.data[0] >> 4) == 2;
    if (now == 4 * kMs) {
      EXPECT_EQ(n, 1U);
    }
    if (now == 5 * kMs) {
      EXPECT_EQ(n, 2U);
    }
    if (now == 10 * kMs) {
      EXPECT_EQ(n, 3U);
    }
  }
  ASSERT_EQ(p.got_b.size(), 1U);
  EXPECT_EQ(p.got_b[0], msg);
}

TEST(IsoTp, LostConsecutiveFrameTimesOutTheReceiver) {
  Pair p;
  int cf = 0;
  p.drop = [&](const CanFrame& f) { return (f.data[0] >> 4) == 2 && ++cf == 2; };
  ASSERT_TRUE(p.a.send(pattern(40), 0));
  p.settle(0);
  // The next CF arrives out of sequence: abort, and the stream is dead until a new message.
  EXPECT_EQ(p.b.error_count(IsoTpError::WrongSequence), 1U);
  EXPECT_TRUE(p.got_b.empty());
  EXPECT_FALSE(p.b.receiving());
}

TEST(IsoTp, ReceiverTimesOutAfterNCrWhenNothingMoreArrives) {
  Pair p;
  p.drop = [](const CanFrame& f) { return (f.data[0] >> 4) == 2; };  // every CF lost
  ASSERT_TRUE(p.a.send(pattern(40), 0));
  p.settle(0);
  EXPECT_TRUE(p.b.receiving());
  p.b.tick(999 * kMs);
  EXPECT_TRUE(p.b.receiving());  // exactly N_Cr = 1 s is not yet a timeout
  p.b.tick(1000 * kMs);
  EXPECT_TRUE(p.b.receiving());
  p.b.tick(1000 * kMs + 1);
  EXPECT_FALSE(p.b.receiving());
  EXPECT_EQ(p.b.error_count(IsoTpError::RxTimeout), 1U);
}

TEST(IsoTp, SenderTimesOutWithoutFlowControl) {
  Pair p;
  p.drop = [](const CanFrame& f) { return (f.data[0] >> 4) == 3; };  // FC lost
  ASSERT_TRUE(p.a.send(pattern(40), 0));
  p.settle(0);
  EXPECT_TRUE(p.a.sending());
  p.a.tick(1001 * kMs);
  EXPECT_FALSE(p.a.sending());
  EXPECT_EQ(p.a.error_count(IsoTpError::TxTimeout), 1U);
  EXPECT_TRUE(p.a.send(pattern(8), 1002 * kMs));  // usable again
}

TEST(IsoTp, ProtocolErrorsAreCountedNotThrown) {
  Pair p;
  p.b.on_frame(raw(0x7E0, {0x21, 1, 2, 3, 4, 5, 6, 7}), 0);
  EXPECT_EQ(p.b.error_count(IsoTpError::UnexpectedCf), 1U);
  p.b.on_frame(raw(0x7E0, {0x08, 1, 2, 3, 4, 5, 6, 7}), 0);  // SF length 8 is invalid
  p.b.on_frame(raw(0x7E0, {0x10, 0x07, 1, 2, 3, 4, 5, 6}), 0);  // FF shorter than 8
  EXPECT_EQ(p.b.error_count(IsoTpError::BadFrame), 2U);
  p.b.on_frame(raw(0x7E0, {0x10, 0x14, 1, 2, 3, 4, 5, 6}), 0);  // valid FF, 20 bytes
  p.b.on_frame(raw(0x7E0, {0x03, 9, 9, 9}), 1);  // a new SF interrupts it
  EXPECT_EQ(p.b.error_count(IsoTpError::Interrupted), 1U);
  ASSERT_EQ(p.got_b.size(), 1U);
  EXPECT_EQ(p.got_b[0], (std::vector<std::uint8_t>{9, 9, 9}));
  p.b.on_frame(raw(0x123, {0x03, 1, 2, 3}), 2);  // other ids are ignored entirely
  EXPECT_EQ(p.got_b.size(), 1U);
}

TEST(IsoTp, OverflowAndWaitFlowControl) {
  Pair p;
  p.drop = [](const CanFrame& f) { return (f.data[0] >> 4) == 3; };
  ASSERT_TRUE(p.a.send(pattern(40), 0));
  p.settle(0);
  p.a.on_frame(raw(0x7E8, {0x31, 0, 0}), 500 * kMs);  // wait: restarts N_Bs
  p.a.tick(1400 * kMs);
  EXPECT_TRUE(p.a.sending());
  p.a.on_frame(raw(0x7E8, {0x32, 0, 0}), 1500 * kMs);  // overflow aborts
  EXPECT_FALSE(p.a.sending());
  EXPECT_EQ(p.a.error_count(IsoTpError::Overflow), 1U);
}
