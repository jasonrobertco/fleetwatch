#include <gtest/gtest.h>

#include <cmath>
#include <memory>
#include <vector>

#include "sil/generated/messages.hpp"
#include "sil/in_process_bus.hpp"
#include "sil/plant.hpp"
#include "sil/rng.hpp"

using namespace sil;

namespace {
constexpr Nanos kMs = 1'000'000;

struct Rig {
  InProcessBus bus;
  PlantParams params;
  std::vector<dbc::PlantSensor> sensor;
  NodeId ecu;
  std::unique_ptr<Plant> plant;
  Nanos now = 0;

  explicit Rig(PlantParams p) : params(p) {
    ecu = bus.attach("ecu", [this](const CanFrame& f, Nanos) {
      if (auto m = dbc::PlantSensor::unpack(f.payload()); m && f.id == dbc::PlantSensor::kId) {
        sensor.push_back(*m);
      }
    });
    plant = std::make_unique<Plant>(bus, params, 7);
  }
  void command(double pct) {
    dbc::ValveCmd c;
    c.valve_cmd = pct;
    bus.transmit(ecu, make_frame(dbc::ValveCmd::kId, c.pack()), now);
  }
  void run_ms(int n) {
    for (int i = 0; i < n; ++i) {
      plant->step(now);
      now += kMs;
      bus.poll(now);
    }
  }
};

PlantParams quiet() {
  PlantParams p;
  p.sensor_sigma_c = 0.0;
  return p;
}
}  // namespace

TEST(Rng, SplitMix64ReferenceVector) {
  Rng r(0);
  EXPECT_EQ(r.next_u64(), 0xE220A8397B1DCDAFULL);
  EXPECT_EQ(r.next_u64(), 0x6E789E6AA1B965F4ULL);
  EXPECT_EQ(r.next_u64(), 0x06C45D188009454FULL);
}

TEST(Rng, GaussianHasUnitMomentsAndIsReproducible) {
  Rng a(42), b(42);
  double sum = 0, sq = 0;
  constexpr int n = 200000;
  for (int i = 0; i < n; ++i) {
    const double x = a.gaussian();
    EXPECT_EQ(x, b.gaussian());
    sum += x;
    sq += x * x;
  }
  EXPECT_NEAR(sum / n, 0.0, 0.01);
  EXPECT_NEAR(sq / n, 1.0, 0.02);
}

TEST(Plant, ValveFollowsCommandAtTheRateLimit) {
  Rig r(quiet());
  r.command(50.0);
  r.run_ms(1000);  // 1 s at 20 %/s: 20 % (the command takes ~0.2 ms to arrive)
  EXPECT_NEAR(r.plant->valve_pct(), 20.0, 0.05);
  r.run_ms(2000);
  EXPECT_NEAR(r.plant->valve_pct(), 50.0, 1e-9);  // arrives and then holds
  r.command(0.0);
  r.run_ms(500);
  EXPECT_NEAR(r.plant->valve_pct(), 40.0, 0.05);  // falling at the same rate
}

TEST(Plant, FluidIsFirstOrderTowardTheMixedEquilibrium) {
  PlantParams p = quiet();
  p.initial_valve_pct = 100.0;  // no actuator motion: isolate the lag
  Rig r(p);
  r.command(100.0);
  const double t0 = p.initial_fluid_c;
  const double eq = p.hot_supply_c;
  r.run_ms(static_cast<int>(p.tau_s * 1000));  // one time constant
  const double got = r.plant->fluid_c();
  EXPECT_NEAR((got - t0) / (eq - t0), 1.0 - std::exp(-1.0), 0.002);
  r.run_ms(static_cast<int>(4 * p.tau_s * 1000));  // five in total
  EXPECT_NEAR((r.plant->fluid_c() - t0) / (eq - t0), 1.0 - std::exp(-5.0), 0.002);
}

TEST(Plant, PublishesQuantizedNoisySamplesWithAnIncrementingSequence) {
  PlantParams p;
  p.initial_valve_pct = 100.0 * (20.0 - p.cold_supply_c) / (p.hot_supply_c - p.cold_supply_c);  // equilibrium at 20 degC
  Rig r(p);
  r.run_ms(300);
  ASSERT_EQ(r.sensor.size(), 300U);
  for (std::size_t i = 0; i < r.sensor.size(); ++i) EXPECT_EQ(r.sensor[i].sensor_seq, i & 0xFF);
  double sq = 0;
  for (const auto& s : r.sensor) sq += std::pow(s.fluid_temp - 20.0, 2);
  const double rms = std::sqrt(sq / 300);
  EXPECT_GT(rms, 0.03);  // sigma 0.05 degC
  EXPECT_LT(rms, 0.08);
}

TEST(Plant, StuckSensorHoldsTheLastReadingWhilePhysicsContinues) {
  PlantParams p;
  p.initial_valve_pct = 100.0;
  Rig r(p);
  r.command(100.0);
  r.run_ms(2000);
  const double held = r.sensor.back().fluid_temp;
  r.plant->set_sensor_stuck(true);
  const double true_before = r.plant->fluid_c();
  r.run_ms(2000);
  for (std::size_t i = r.sensor.size() - 2000; i < r.sensor.size(); ++i) {
    EXPECT_EQ(r.sensor[i].fluid_temp, held);
  }
  EXPECT_GT(r.plant->fluid_c(), true_before + 1.0);  // the real fluid kept warming
  r.plant->set_sensor_stuck(false);
  r.run_ms(10);
  EXPECT_NE(r.sensor.back().fluid_temp, held);
}
