#pragma once
// Discrete PID with output clamping and conditional-integration anti-windup.
//
//   u = Kp*e + I + D,  e = setpoint - y
//   I += Ki*e*dt, but only when that does not push a saturated output further
//     into saturation (u > max and e > 0, or u < min and e < 0 freezes I), and
//     I itself is clamped to [min, max].
//   D acts on the measurement, not the error (no kick on a setpoint change):
//     D = -Kd * d/dt(y_f),  y_f a first-order low-pass of y with time constant tau_d.
// Units: output and I in percent, gains in percent per degC (Kp), per degC.s (Ki)
// and percent.s per degC (Kd).

#include <algorithm>

namespace sil {

struct PidConfig {
  double kp = 0.0;
  double ki = 0.0;
  double kd = 0.0;
  double tau_d_s = 0.2;  // derivative filter time constant
  double out_min = 0.0;
  double out_max = 100.0;
  double dt_s = 0.001;
};

class Pid {
 public:
  explicit Pid(PidConfig c) : c_(c) {}

  double update(double setpoint, double y) {
    if (!primed_) {
      y_filtered_ = y;
      primed_ = true;
    }
    const double alpha = c_.dt_s / (c_.tau_d_s + c_.dt_s);
    const double y_prev = y_filtered_;
    y_filtered_ += alpha * (y - y_filtered_);
    const double d = -c_.kd * (y_filtered_ - y_prev) / c_.dt_s;

    const double e = setpoint - y;
    const double u_unsat = c_.kp * e + integral_ + d;
    const bool pushing_further = (u_unsat > c_.out_max && e > 0.0) || (u_unsat < c_.out_min && e < 0.0);
    if (!pushing_further) {
      integral_ = std::clamp(integral_ + c_.ki * e * c_.dt_s, c_.out_min, c_.out_max);
    }
    saturated_ = u_unsat > c_.out_max || u_unsat < c_.out_min;
    return std::clamp(u_unsat, c_.out_min, c_.out_max);
  }

  void reset() {
    integral_ = 0.0;
    primed_ = false;
    saturated_ = false;
  }

  double integral() const { return integral_; }
  bool saturated() const { return saturated_; }
  const PidConfig& config() const { return c_; }

 private:
  PidConfig c_;
  double integral_ = 0.0;
  double y_filtered_ = 0.0;
  bool primed_ = false;
  bool saturated_ = false;
};

}  // namespace sil
