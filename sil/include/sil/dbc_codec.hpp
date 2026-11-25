#pragma once
// Bit-level signal codec shared by every generated message (generated/messages.hpp).
//
// Conventions, identical to fleetwatch.decode.decode_can_signal:
//  - Intel (@1): start_bit is the signal's least significant bit; bit n of the
//    signal sits at absolute bit start_bit + n, numbered byte * 8 + bit.
//  - Motorola (@0): start_bit is the signal's most significant bit. Walk down
//    through the byte, then jump to bit 7 of the next byte (DBC sawtooth).
//  - physical = raw * scale + offset.
//
// Packing out of range (documented choice): saturate. A physical or integer
// value outside what the signal's bit width can hold is clamped to the nearest
// representable raw value; NaN packs as raw 0. The DBC [min|max] is advisory
// and is not enforced. Physical values round to nearest, ties away from zero.

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace sil::dbc {

enum class ByteOrder : std::uint8_t { Intel, Motorola };

struct Signal {
  std::string_view name;
  unsigned start_bit;
  unsigned length;  // 1..64
  ByteOrder order;
  bool is_signed;
  double scale;
  double offset;
  std::string_view unit;
};

struct MessageInfo {
  std::string_view name;
  std::uint32_t id;
  std::size_t dlc;
  std::span<const Signal> signals;
};

constexpr std::uint64_t raw_mask(unsigned length) {
  return length >= 64 ? ~std::uint64_t{0} : (std::uint64_t{1} << length) - 1;
}

constexpr std::int64_t signed_max(unsigned length) {
  return static_cast<std::int64_t>(raw_mask(length) >> 1);
}

constexpr std::int64_t signed_min(unsigned length) { return -signed_max(length) - 1; }

constexpr std::int64_t sign_extend(std::uint64_t raw, unsigned length) {
  if (length >= 64) return static_cast<std::int64_t>(raw);
  const std::uint64_t sign = std::uint64_t{1} << (length - 1);
  return static_cast<std::int64_t>((raw ^ sign) - sign);
}

// Place `raw` (already masked to the signal width) into data. Bits that fall
// outside dlc are skipped; the code generator rejects such signals up front.
constexpr void insert_raw(std::uint8_t* data, std::size_t dlc, const Signal& s,
                          std::uint64_t raw) {
  unsigned abs_bit = s.start_bit;
  for (unsigned i = 0; i < s.length; ++i) {
    // Intel walks up from the LSB; Motorola walks down from the MSB.
    const unsigned n = s.order == ByteOrder::Intel ? i : s.length - 1 - i;
    const std::size_t byte = abs_bit / 8;
    const unsigned bit = abs_bit % 8;
    if (byte < dlc) {
      const auto v = static_cast<std::uint8_t>((raw >> n) & 1U);
      data[byte] = static_cast<std::uint8_t>((data[byte] & ~(1U << bit)) | (v << bit));
    }
    if (s.order == ByteOrder::Intel) {
      ++abs_bit;
    } else if (bit == 0) {
      abs_bit += 15;  // top bit (7) of the next byte
    } else {
      --abs_bit;
    }
  }
}

constexpr std::uint64_t extract_raw(const std::uint8_t* data, std::size_t dlc, const Signal& s) {
  std::uint64_t raw = 0;
  unsigned abs_bit = s.start_bit;
  for (unsigned i = 0; i < s.length; ++i) {
    const unsigned n = s.order == ByteOrder::Intel ? i : s.length - 1 - i;
    const std::size_t byte = abs_bit / 8;
    const unsigned bit = abs_bit % 8;
    if (byte < dlc && ((data[byte] >> bit) & 1U) != 0) raw |= std::uint64_t{1} << n;
    if (s.order == ByteOrder::Intel) {
      ++abs_bit;
    } else if (bit == 0) {
      abs_bit += 15;
    } else {
      --abs_bit;
    }
  }
  return raw;
}

// Scaled signals (width <= 52 bits so a double holds the raw value exactly).
constexpr std::uint64_t encode_phys(const Signal& s, double physical) {
  if (physical != physical) return 0;  // NaN
  const double raw = (physical - s.offset) / s.scale;
  const double lo = s.is_signed ? static_cast<double>(signed_min(s.length)) : 0.0;
  const double hi = s.is_signed ? static_cast<double>(signed_max(s.length))
                                : static_cast<double>(raw_mask(s.length));
  if (raw <= lo) return static_cast<std::uint64_t>(static_cast<std::int64_t>(lo)) & raw_mask(s.length);
  if (raw >= hi) return static_cast<std::uint64_t>(static_cast<std::int64_t>(hi)) & raw_mask(s.length);
  const std::int64_t r = raw >= 0 ? static_cast<std::int64_t>(raw + 0.5)
                                  : -static_cast<std::int64_t>(-raw + 0.5);
  return static_cast<std::uint64_t>(r) & raw_mask(s.length);
}

constexpr double decode_phys(const Signal& s, std::uint64_t raw) {
  const double r = s.is_signed ? static_cast<double>(sign_extend(raw, s.length))
                               : static_cast<double>(raw);
  return r * s.scale + s.offset;
}

// Exact integer signals (scale 1, offset 0).
constexpr std::uint64_t encode_uint(const Signal& s, std::uint64_t v) {
  const std::uint64_t m = raw_mask(s.length);
  return v > m ? m : v;
}

constexpr std::uint64_t encode_sint(const Signal& s, std::int64_t v) {
  const std::int64_t lo = signed_min(s.length);
  const std::int64_t hi = signed_max(s.length);
  v = v < lo ? lo : (v > hi ? hi : v);
  return static_cast<std::uint64_t>(v) & raw_mask(s.length);
}

constexpr std::uint64_t decode_uint(const Signal&, std::uint64_t raw) { return raw; }

constexpr std::int64_t decode_sint(const Signal& s, std::uint64_t raw) {
  return sign_extend(raw, s.length);
}

}  // namespace sil::dbc
