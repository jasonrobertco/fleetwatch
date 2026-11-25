#pragma once
// ISO 11898-1 error counters for one node. Same rules as fleetwatch/can_bus.py
// FaultConfinement, event for event:
//   tx error +8 TEC, tx ok -1 TEC (floor 0); rx error +1 REC, rx ok -1 REC
//   (floor 0, and a REC above 127 is clamped to 127 by the next good frame);
//   passive at TEC or REC >= 128; bus-off when TEC > 255; bus-off is sticky and
//   ignores events until recover() after 128 sequences of 11 recessive bits,
//   which resets both counters to 0.

#include <cstdint>
#include <vector>

namespace sil {

inline constexpr int kPassiveLimit = 128;
inline constexpr int kBusOffLimit = 255;
inline constexpr std::uint64_t kRecoverySequences = 128;

enum class NodeState : std::uint8_t { ErrorActive, ErrorPassive, BusOff };

struct Transition {
  int step;  // index of the event (0-based) that caused the change
  NodeState from;
  NodeState to;
  friend bool operator==(const Transition&, const Transition&) = default;
};

class FaultConfinement {
 public:
  void tx_error();
  void tx_success();
  void rx_error();
  void rx_success();
  void observe_recessive_sequences(std::uint64_t n);  // only counts while bus-off
  bool recover();  // false (and no change) unless bus-off with >= 128 sequences

  int tec() const { return tec_; }
  int rec() const { return rec_; }
  NodeState state() const { return state_; }
  const std::vector<Transition>& transitions() const { return transitions_; }

 private:
  bool begin();  // advances the step; false means the event is ignored (bus-off)
  void update();
  void set_state(NodeState s);

  int tec_ = 0;
  int rec_ = 0;
  NodeState state_ = NodeState::ErrorActive;
  int step_ = -1;
  std::uint64_t recessive_seqs_ = 0;
  std::vector<Transition> transitions_;
};

}  // namespace sil
