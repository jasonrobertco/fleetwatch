#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "sil/dtc.hpp"
#include "sil/ecu.hpp"
#include "sil/ecu_params.hpp"
#include "sil/generated/messages.hpp"
#include "sil/in_process_bus.hpp"
#include "sil/plant.hpp"

using namespace sil;

namespace {
constexpr Nanos kUs = 1'000;
constexpr Nanos kMs = 1'000'000;

// Closed loop without the scheduler: per millisecond the plant steps at +0, the
// ECU control at +300 us, and the ECU monitor/telemetry every 10th millisecond at +700 us.
struct Loop {
  InProcessBus bus;
  std::unique_ptr<Plant> plant;
  std::unique_ptr<Ecu> ecu;
  std::vector<dbc::EcuTelemetry> telemetry;
  Nanos now = 0;
  int ms = 0;

  explicit Loop(double setpoint = 50.0, PlantParams pp = PlantParams{}) {
    plant = std::make_unique<Plant>(bus, pp, 1);
    ecu = std::make_unique<Ecu>(bus, EcuConfig{setpoint});
    const NodeId obs = bus.attach("obs", [this](const CanFrame& f, Nanos) {
      if (f.id == dbc::EcuTelemetry::kId) telemetry.push_back(*dbc::EcuTelemetry::unpack(f.payload()));
    });
    (void)obs;
  }
  void run_ms(int n) {
    for (int i = 0; i < n; ++i, ++ms) {
      const Nanos t = static_cast<Nanos>(ms) * kMs;
      bus.poll(t);
      plant->step(t);
      bus.poll(t + 300 * kUs);
      ecu->control_step(t + 300 * kUs);
      if (ms % 10 == 0) {
        bus.poll(t + 700 * kUs);
        ecu->monitor_step(t + 700 * kUs);
      }
      bus.poll(t + kMs);
    }
    now = static_cast<Nanos>(ms) * kMs;
  }
};
}  // namespace

TEST(DtcStatus, FollowsIso14229BitsAndConfirmsAfterTheDebounce) {
  Dtc d(0x011629, 3);
  EXPECT_EQ(d.status(), 0x40);  // not completed this cycle
  d.report(false);
  EXPECT_EQ(d.status(), 0x00);  // ran and passed: nothing to report
  d.report(true);
  EXPECT_EQ(d.status(), 0x07);  // testFailed | failedThisCycle | pending
  d.report(false);
  EXPECT_EQ(d.status(), 0x06);  // current test passed again, history stays
  d.report(true);
  d.report(true);
  EXPECT_EQ(d.status() & dtc_bit::kConfirmed, 0);  // two in a row is not three
  d.report(true);
  EXPECT_EQ(d.status(), 0x0B);  // confirmed, no longer pending
  d.report(false);
  EXPECT_EQ(d.status(), 0x0A);  // confirmed is latched
  d.start_operation_cycle();
  EXPECT_EQ(d.status(), 0x40);
}

TEST(Ecu, FirstMonitorRunClearsTestNotCompleted) {
  Loop l;
  for (const auto& d : l.ecu->dtcs()) EXPECT_EQ(d.status(), 0x40);
  l.run_ms(1);
  EXPECT_EQ(l.ecu->dtcs()[0].status(), 0x00);
}

TEST(Ecu, ReachesTheSetpointWithoutRaisingAnyFault) {
  Loop l;
  l.run_ms(90'000);
  EXPECT_NEAR(l.plant->fluid_c(), 50.0, 0.3);
  for (const auto& d : l.ecu->dtcs()) EXPECT_EQ(d.status(), 0x00);
  EXPECT_EQ(l.ecu->fault_flags(), 0U);
  ASSERT_FALSE(l.telemetry.empty());
  EXPECT_EQ(l.telemetry.back().setpoint, 50.0);
}

TEST(Ecu, ValveCommandStaysClampedAndTheIntegratorDoesNotWindUp) {
  Loop l;
  double max_cmd = 0, min_cmd = 100;
  double peak_temp = 0;
  for (int s = 0; s < 90; ++s) {
    l.run_ms(1000);
    max_cmd = std::max(max_cmd, l.ecu->valve_cmd_pct());
    min_cmd = std::min(min_cmd, l.ecu->valve_cmd_pct());
    peak_temp = std::max(peak_temp, l.plant->fluid_c());
    EXPECT_GE(l.ecu->pid().integral(), 0.0);
    EXPECT_LE(l.ecu->pid().integral(), 100.0);
  }
  EXPECT_LE(max_cmd, 100.0);
  EXPECT_GE(min_cmd, 0.0);
  // Starting 30 degC below the setpoint saturates the output for a while; without
  // anti-windup the overshoot would be tens of degrees.
  EXPECT_LT(peak_temp, 50.0 + 3.0);
}

TEST(Ecu, StuckSensorConfirmsAfterNSamplesPlusTheDebounce) {
  Loop l;
  l.run_ms(60'000);
  ASSERT_EQ(l.ecu->fault_flags(), 0U);
  l.plant->set_sensor_stuck(true);
  const int inject_ms = l.ms;
  int confirmed_at = -1, first_fail = -1;
  while (l.ms < inject_ms + 500) {
    l.run_ms(1);
    if (first_fail < 0 && (l.ecu->fault_flags() & fault_flag::kStuckFailing)) first_fail = l.ms - inject_ms;
    if (confirmed_at < 0 && (l.ecu->fault_flags() & fault_flag::kStuckConfirmed)) confirmed_at = l.ms - inject_ms;
  }
  ASSERT_GT(first_fail, 0);
  // N = 10 identical samples (about 10 ms), seen by the next 10 ms monitor run.
  EXPECT_LE(first_fail, 21);
  // Then kConfirmRuns - 1 more runs at 10 ms.
  EXPECT_GE(confirmed_at - first_fail, 10 * (ecu_params::kConfirmRuns - 1) - 10);
  EXPECT_LE(confirmed_at - first_fail, 10 * ecu_params::kConfirmRuns + 10);
  EXPECT_EQ(l.ecu->dtcs()[Ecu::kStuck].status() & 0x0F, 0x0B);
  EXPECT_EQ(l.ecu->dtcs()[Ecu::kRange].status(), 0x00);
}

TEST(Ecu, NoFalseStuckAlarmOverAHealthyRun) {
  Loop l;
  l.run_ms(120'000);
  EXPECT_EQ(l.ecu->dtcs()[Ecu::kStuck].status(), 0x00);
}

TEST(Ecu, OutOfRangeSampleRaisesTheRangeDtc) {
  PlantParams hot;
  hot.initial_fluid_c = 200.0;  // far beyond the 150 degC sensor limit
  hot.initial_valve_pct = 100.0;
  Loop l(50.0, hot);
  l.run_ms(100);
  EXPECT_TRUE(l.ecu->dtcs()[Ecu::kRange].failing() || l.ecu->dtcs()[Ecu::kRange].confirmed());
  EXPECT_NE(l.ecu->dtcs()[Ecu::kRange].status() & dtc_bit::kTestFailedThisCycle, 0);
}

TEST(Ecu, UnreachableSetpointRaisesTheSetpointDtcAfterTheTimeLimit) {
  Loop l(90.0);  // the hot supply is only 80 degC
  l.run_ms(static_cast<int>(ecu_params::kSetpointTimeLimitS * 1000) - 2000);
  EXPECT_EQ(l.ecu->dtcs()[Ecu::kSetpoint].status(), 0x00);
  l.run_ms(4000 + 10 * ecu_params::kConfirmRuns + 20);
  EXPECT_NE(l.ecu->fault_flags() & fault_flag::kSetpointConfirmed, 0U);
}

TEST(Ecu, TelemetryMirrorsStateAndCountsModulo16) {
  Loop l;
  l.run_ms(500);
  ASSERT_GE(l.telemetry.size(), 40U);
  for (std::size_t i = 0; i < l.telemetry.size(); ++i) EXPECT_EQ(l.telemetry[i].counter, i & 0xF);
  EXPECT_NEAR(l.telemetry.back().fluid_temp, l.plant->fluid_c(), 0.5);
}
