#pragma once
// Plant parameters: a small liquid heat-exchanger loop with a three-way
// thermal control valve that mixes a hot and a cold supply.
//
// WHERE THE VALUES COME FROM: they are illustrative, order-of-magnitude
// numbers for a small heating/cooling loop, chosen once, before any controller
// was written, and not fitted to any real hardware. They are NOT to be tuned
// afterwards to make a requirement pass; the controller is tuned to the plant,
// never the other way round.
//
//  hot supply 80 degC, cold supply 15 degC : typical low-temperature hot water
//      and a chilled/ambient utility.
//  tau 8 s : loop volume / volumetric flow, e.g. 2 L / 0.25 L/s. Small loops
//      sit in the 1..30 s range.
//  valve rate 20 %/s : a 5 s full-stroke electric actuator; small ones span
//      roughly 2..30 s.
//  sensor noise sigma 0.05 degC : a decent RTD or thermistor channel after the
//      ADC. The 0.01 degC DBC resolution then quantizes it.
//  step 1 ms : the plant task period (1 kHz).

namespace sil {

struct PlantParams {
  double hot_supply_c = 80.0;
  double cold_supply_c = 15.0;
  double tau_s = 8.0;
  double valve_rate_pct_per_s = 20.0;
  double sensor_sigma_c = 0.05;
  double initial_fluid_c = 20.0;
  double initial_valve_pct = 0.0;
  double step_s = 0.001;
};

}  // namespace sil
