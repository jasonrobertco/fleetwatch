#pragma once
// ECU calibration. Everything here is a fixed design decision made against the
// fixed plant in plant_params.hpp; scenarios do not override it.

#include <cstdint>

namespace sil::ecu_params {

// --- PID gains ---------------------------------------------------------------
// Tuned against the plant by the IMC / lambda rule for a first-order process
// K/(tau s + 1): Kp = tau / (K * lambda), Ti = tau (so Ki = Kp / Ti), with
//   K = (T_hot - T_cold) / 100 = 0.65 degC per percent valve,
//   tau = 8 s, lambda = 3 s (closed-loop time constant)  ->  Kp = 4.10, Ki = 0.513.
// A small derivative term (Td = 0.1 s, Kd = Kp * Td) behind a 0.2 s filter.
inline constexpr double kKp = 4.10;
inline constexpr double kKi = 0.513;
inline constexpr double kKd = 0.41;
inline constexpr double kDerivativeFilterS = 0.2;

// --- Monitors ----------------------------------------------------------------
// Monitors run every telemetry period (10 ms).
inline constexpr double kSensorMinC = -40.0;  // plausible range of the sensor
inline constexpr double kSensorMaxC = 150.0;

// Stuck sensor: the raw value is unchanged for this many consecutive fresh
// samples. A healthy channel has Gaussian noise of sigma = 5 counts (0.05 degC
// at 0.01 degC per count), so two consecutive samples are equal with probability
// about 1/(2 sqrt(pi) sigma) = 5.6 %. The chance of 10 equal in a row is about
// 0.056^9 = 1e-11 per sample, i.e. roughly one false alarm in 1e5 seconds of
// 1 kHz data. At 1 kHz, N = 10 detects a freeze within 10 ms.
inline constexpr unsigned kStuckSamples = 10;

// Setpoint not reached: |T - setpoint| above the band for this long, continuously.
// The warm-up from 20 to 50 degC takes tens of seconds, so the limit is generous.
inline constexpr double kSetpointBandC = 2.0;
inline constexpr double kSetpointTimeLimitS = 40.0;

// --- DTC confirmation --------------------------------------------------------
// A DTC is confirmed after this many consecutive failed monitor runs (50 ms).
// STAND-IN: the real confirmation rule (fault counters, operation-cycle counts,
// aging, per-DTC thresholds) is defined by each OEM; this is only a simple
// debounce so the harness has something to time.
inline constexpr unsigned kConfirmRuns = 5;

// DTCs, 24 bit = 16 bit fault code + failure-type byte. Codes are chosen so that
// fleetwatch.diagnostics.format_dtc renders them as familiar coolant-temperature
// codes; the failure-type bytes are illustrative, not looked up in J2012-DA.
inline constexpr std::uint32_t kDtcSensorRange = 0x01181C;    // P0118
inline constexpr std::uint32_t kDtcSensorStuck = 0x011629;    // P0116
inline constexpr std::uint32_t kDtcSetpointNotReached = 0x012800;  // P0128

}  // namespace sil::ecu_params
