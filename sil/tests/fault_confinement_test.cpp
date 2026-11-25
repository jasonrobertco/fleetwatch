#include <gtest/gtest.h>

#include "sil/fault_confinement.hpp"

using namespace sil;

// Mirrors tests/test_can_bus.py so the C++ and Python rules cannot drift apart.

TEST(FaultConfinement, StartsErrorActive) {
  FaultConfinement fc;
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
  EXPECT_EQ(fc.tec(), 0);
  EXPECT_EQ(fc.rec(), 0);
  EXPECT_TRUE(fc.transitions().empty());
}

TEST(FaultConfinement, SixteenTxErrorsIsPassiveBoundary) {
  FaultConfinement fc;
  for (int i = 0; i < 15; ++i) fc.tx_error();
  EXPECT_EQ(fc.tec(), 120);
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
  fc.tx_error();
  EXPECT_EQ(fc.tec(), 128);
  EXPECT_EQ(fc.state(), NodeState::ErrorPassive);
  ASSERT_EQ(fc.transitions().size(), 1U);
  EXPECT_EQ(fc.transitions()[0], (Transition{15, NodeState::ErrorActive, NodeState::ErrorPassive}));
}

TEST(FaultConfinement, ThirtyTwoTxErrorsIsBusOffBoundary) {
  FaultConfinement fc;
  for (int i = 0; i < 31; ++i) fc.tx_error();
  EXPECT_EQ(fc.tec(), 248);
  EXPECT_EQ(fc.state(), NodeState::ErrorPassive);
  fc.tx_error();
  EXPECT_EQ(fc.tec(), 256);
  EXPECT_EQ(fc.state(), NodeState::BusOff);
  EXPECT_EQ(fc.transitions().back().step, 31);
}

TEST(FaultConfinement, RecAloneGoesPassiveButNeverBusOff) {
  FaultConfinement fc;
  for (int i = 0; i < 127; ++i) fc.rx_error();
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
  fc.rx_error();
  EXPECT_EQ(fc.rec(), 128);
  EXPECT_EQ(fc.state(), NodeState::ErrorPassive);
  for (int i = 0; i < 5000; ++i) fc.rx_error();
  EXPECT_EQ(fc.state(), NodeState::ErrorPassive);
  EXPECT_EQ(fc.tec(), 0);
}

TEST(FaultConfinement, SuccessesFloorAtZeroAndWalkBackToActive) {
  FaultConfinement fc;
  fc.tx_success();
  fc.rx_success();
  EXPECT_EQ(fc.tec(), 0);
  EXPECT_EQ(fc.rec(), 0);
  for (int i = 0; i < 16; ++i) fc.tx_error();
  fc.tx_success();
  EXPECT_EQ(fc.tec(), 127);
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
}

TEST(FaultConfinement, RxSuccessClampsRecAbove127) {
  FaultConfinement fc;
  for (int i = 0; i < 200; ++i) fc.rx_error();
  fc.rx_success();
  EXPECT_EQ(fc.rec(), 127);
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
}

TEST(FaultConfinement, BusOffIsStickyAndRecoveryNeeds128Sequences) {
  FaultConfinement fc;
  for (int i = 0; i < 32; ++i) fc.tx_error();
  for (int i = 0; i < 1000; ++i) {
    fc.tx_success();
    fc.rx_success();
  }
  EXPECT_EQ(fc.state(), NodeState::BusOff);
  EXPECT_EQ(fc.tec(), 256);
  fc.observe_recessive_sequences(127);
  EXPECT_FALSE(fc.recover());
  fc.observe_recessive_sequences(1);
  EXPECT_TRUE(fc.recover());
  EXPECT_EQ(fc.state(), NodeState::ErrorActive);
  EXPECT_EQ(fc.tec(), 0);
  EXPECT_EQ(fc.rec(), 0);
  // The counter was consumed: a second bus-off needs a fresh 128.
  for (int i = 0; i < 32; ++i) fc.tx_error();
  EXPECT_FALSE(fc.recover());
}
