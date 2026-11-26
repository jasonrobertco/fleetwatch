#include "sil/plant.hpp"

#include <algorithm>

#include "sil/generated/messages.hpp"

namespace sil {

Plant::Plant(Bus& bus, PlantParams params, std::uint64_t seed)
    : bus_(bus),
      params_(params),
      rng_(derive_seed(seed, 1)),
      commanded_pct_(params.initial_valve_pct),
      valve_pct_(params.initial_valve_pct),
      fluid_c_(params.initial_fluid_c),
      last_reading_c_(params.initial_fluid_c) {
  node_ = bus_.attach("plant", [this](const CanFrame& f, Nanos) {
    if (f.id != dbc::ValveCmd::kId) return;
    if (const auto m = dbc::ValveCmd::unpack(f.payload())) commanded_pct_ = m->valve_cmd;
  });
}

void Plant::step(Nanos now) {
  const double dt = params_.step_s;
  const double target = std::clamp(commanded_pct_, 0.0, 100.0);
  const double max_move = params_.valve_rate_pct_per_s * dt;
  valve_pct_ += std::clamp(target - valve_pct_, -max_move, max_move);

  const double t_eq =
      params_.cold_supply_c + (params_.hot_supply_c - params_.cold_supply_c) * valve_pct_ / 100.0;
  fluid_c_ += dt / params_.tau_s * (t_eq - fluid_c_);

  // Draw even when stuck so the noise stream does not depend on the fault window.
  const double noisy = fluid_c_ + params_.sensor_sigma_c * rng_.gaussian();
  if (!stuck_) last_reading_c_ = noisy;

  dbc::PlantSensor m;
  m.fluid_temp = last_reading_c_;
  m.sensor_seq = seq_++ & 0xFF;
  const auto bytes = m.pack();
  bus_.transmit(node_, make_frame(dbc::PlantSensor::kId, bytes), now);
}

}  // namespace sil
