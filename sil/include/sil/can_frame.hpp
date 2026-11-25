#pragma once
// Classic CAN data frame with an 11-bit identifier (no extended IDs, no RTR, no CAN FD).

#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace sil {

inline constexpr std::uint32_t kMaxStandardId = 0x7FF;

struct CanFrame {
  std::uint32_t id = 0;
  std::uint8_t dlc = 0;  // 0..8
  std::array<std::uint8_t, 8> data{};

  std::span<const std::uint8_t> payload() const { return {data.data(), dlc}; }
  friend bool operator==(const CanFrame&, const CanFrame&) = default;
};

inline CanFrame make_frame(std::uint32_t id, std::span<const std::uint8_t> bytes) {
  if (id > kMaxStandardId) throw std::invalid_argument("CAN id exceeds 11 bits");
  if (bytes.size() > 8) throw std::invalid_argument("classic CAN carries at most 8 bytes");
  CanFrame f;
  f.id = id;
  f.dlc = static_cast<std::uint8_t>(bytes.size());
  for (std::size_t i = 0; i < bytes.size(); ++i) f.data[i] = bytes[i];
  return f;
}

}  // namespace sil
