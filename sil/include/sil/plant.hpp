#pragma once
// Thermal plant node. Reads VALVE_CMD from the bus, advances the physics one
// fixed step per call to step() (the 1 kHz plant task) and publishes PLANT_SENSOR.
//
// Model
//   actuator: actual position moves toward the commanded position (clamped to
//             0..100 %) by at most rate * dt per step.
//   fluid:    T' = (T_eq - T) / tau,  T_eq = T_cold + (T_hot - T_cold) * pos / 100,
//             forward Euler with dt = 1 ms (dt / tau = 1/8000: stable and accurate).
//   sensor:   T + sigma * N(0,1) (Rng::gaussian), quantized by the DBC encoding
//             to 0.01 degC. SensorSeq increments on every published frame.
// Until the first VALVE_CMD arrives the plant holds its initial valve position;
// after that it holds the last command it heard (there is no plant-side timeout).
// Stuck sensor: the plant keeps simulating but publishes the last healthy reading.

#include <cstdint>

#include "sil/bus.hpp"
#include "sil/plant_params.hpp"
#include "sil/rng.hpp"

namespace sil {

class Plant {
 public:
  Plant(Bus& bus, PlantParams params, std::uint64_t seed);

  void step(Nanos now);  // physics + publish

  void set_sensor_stuck(bool stuck) { stuck_ = stuck; }
  bool sensor_stuck() const { return stuck_; }

  NodeId node() const { return node_; }
  double valve_pct() const { return valve_pct_; }
  double commanded_pct() const { return commanded_pct_; }
  double fluid_c() const { return fluid_c_; }  // true temperature, no noise
  const PlantParams& params() const { return params_; }

 private:
  Bus& bus_;
  PlantParams params_;
  Rng rng_;
  NodeId node_ = 0;
  double commanded_pct_;
  double valve_pct_;
  double fluid_c_;
  double last_reading_c_;
  bool stuck_ = false;
  std::uint64_t seq_ = 0;
};

}  // namespace sil
