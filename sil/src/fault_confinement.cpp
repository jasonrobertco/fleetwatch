#include "sil/fault_confinement.hpp"

#include <algorithm>

namespace sil {

bool FaultConfinement::begin() {
  ++step_;
  return state_ != NodeState::BusOff;
}

void FaultConfinement::tx_error() {
  if (begin()) {
    tec_ += 8;
    update();
  }
}

void FaultConfinement::tx_success() {
  if (begin()) {
    tec_ = std::max(0, tec_ - 1);
    update();
  }
}

void FaultConfinement::rx_error() {
  if (begin()) {
    rec_ += 1;
    update();
  }
}

void FaultConfinement::rx_success() {
  if (begin()) {
    rec_ = rec_ > 127 ? 127 : std::max(0, rec_ - 1);
    update();
  }
}

void FaultConfinement::observe_recessive_sequences(std::uint64_t n) {
  if (state_ == NodeState::BusOff) recessive_seqs_ += n;
}

bool FaultConfinement::recover() {
  ++step_;
  if (state_ != NodeState::BusOff || recessive_seqs_ < kRecoverySequences) return false;
  tec_ = rec_ = 0;
  recessive_seqs_ = 0;
  set_state(NodeState::ErrorActive);
  return true;
}

void FaultConfinement::update() {
  if (tec_ > kBusOffLimit) {
    set_state(NodeState::BusOff);
  } else if (tec_ >= kPassiveLimit || rec_ >= kPassiveLimit) {
    set_state(NodeState::ErrorPassive);
  } else {
    set_state(NodeState::ErrorActive);
  }
}

void FaultConfinement::set_state(NodeState s) {
  if (s != state_) {
    transitions_.push_back(Transition{step_, state_, s});
    state_ = s;
  }
}

}  // namespace sil
