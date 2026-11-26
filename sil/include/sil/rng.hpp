#pragma once
// Portable pseudo-random numbers. Everything here is integer arithmetic plus
// exact double operations (add, multiply by powers of two), so the output is
// identical under gcc, clang, libstdc++ and libc++. std::normal_distribution
// and friends are implementation-defined and would break bit-identical runs.

#include <cstdint>

namespace sil {

// SplitMix64 (Steele, Lea, Flood 2014; the reference constants from Vigna's
// public-domain splitmix64.c). Seed 0 yields 0xE220A8397B1DCDAF first.
class Rng {
 public:
  explicit Rng(std::uint64_t seed = 0) : state_(seed) {}

  std::uint64_t next_u64() {
    std::uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
  }

  // Uniform in [0, 1): the top 53 bits scaled by 2^-53 (exact).
  double uniform() {
    return static_cast<double>(next_u64() >> 11) * (1.0 / 9007199254740992.0);
  }

  // Approximately standard normal: Irwin-Hall with 12 uniforms, minus 6.
  // Mean 0, variance exactly 1, support [-6, 6] (tails beyond 6 sigma are cut).
  // Chosen over Box-Muller because it needs no log/cos, whose last bit can
  // differ between math libraries.
  double gaussian() {
    double s = 0.0;
    for (int i = 0; i < 12; ++i) s += uniform();
    return s - 6.0;
  }

  // True with probability p (p <= 0 never, p >= 1 always).
  bool chance(double p) { return uniform() < p; }

 private:
  std::uint64_t state_;
};

// Derive an independent stream from a scenario seed and a stream label.
inline std::uint64_t derive_seed(std::uint64_t seed, std::uint64_t stream) {
  return Rng(seed ^ (stream * 0xD6E8FEB86659FD93ULL)).next_u64();
}

}  // namespace sil
