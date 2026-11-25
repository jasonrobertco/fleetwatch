#include "sil/in_process_bus.hpp"

#include <algorithm>
#include <stdexcept>

namespace sil {

InProcessBus::InProcessBus(InProcessBusConfig config) : config_(config) {
  if (config_.bitrate == 0) throw std::invalid_argument("bitrate must be positive");
}

std::uint32_t InProcessBus::frame_bits(std::uint8_t dlc) {
  const std::uint32_t n = dlc;
  return 8 * n + 44 + (34 + 8 * n - 1) / 4;
}

Nanos InProcessBus::bits_to_ns(std::uint64_t bits) const {
  return static_cast<Nanos>(bits * 1'000'000'000ULL / config_.bitrate);
}

NodeId InProcessBus::attach(std::string name, RxHandler on_receive) {
  nodes_.push_back(Node{std::move(name), std::move(on_receive), {}, 0, std::nullopt, 0, 0});
  return nodes_.size() - 1;
}

void InProcessBus::force_tx_errors(NodeId node, unsigned count) {
  nodes_.at(node).forced_tx_errors = count;
}

bool InProcessBus::transmit(NodeId node, const CanFrame& frame, Nanos now) {
  if (node >= nodes_.size()) throw std::out_of_range("unknown node");
  if (frame.id > kMaxStandardId || frame.dlc > 8) throw std::invalid_argument("bad frame");
  if (in_advance_) {
    now = std::max(now, event_time_);  // called from a receive handler
  } else {
    if (now < now_) throw std::logic_error("transmit time is before the bus time");
    advance_to(now);
  }
  update_recovery(now);
  if (nodes_[node].fc.state() == NodeState::BusOff) return false;
  pending_.push_back(Pending{frame, node, now, seq_++});
  return true;
}

void InProcessBus::poll(Nanos now) {
  if (in_advance_) return;
  if (now < now_) throw std::logic_error("poll time is before the bus time");
  advance_to(now);
}

Nanos InProcessBus::arbitration_start() const {
  if (pending_.empty()) return kNever;
  Nanos earliest = kNever;
  for (const auto& p : pending_) earliest = std::min(earliest, p.queued_at);
  return std::max(free_at_, earliest);
}

void InProcessBus::advance_to(Nanos t) {
  in_advance_ = true;
  for (;;) {
    const Nanos next_delivery = deliveries_.empty() ? kNever : deliveries_.begin()->first.first;
    if (in_flight_) {
      if (next_delivery <= in_flight_->end && next_delivery <= t) {
        deliver_next();
      } else if (in_flight_->end <= t) {
        complete();
      } else {
        break;
      }
      continue;
    }
    const Nanos start = arbitration_start();
    // Deliveries up to the arbitration instant go first: a handler may queue a reply
    // that must compete in this very arbitration.
    if (next_delivery <= t && next_delivery <= start) {
      deliver_next();
    } else if (start < t) {
      // A frame that would start exactly at t waits: other nodes may still queue a frame
      // at the same instant, and arbitration must see all of them.
      event_time_ = start;
      start_next();
    } else {
      break;
    }
  }
  now_ = t;
  event_time_ = t;
  update_recovery(t);
  in_advance_ = false;
}

void InProcessBus::start_next() {
  const Nanos start = arbitration_start();
  auto best = pending_.end();
  for (auto it = pending_.begin(); it != pending_.end(); ++it) {
    if (it->queued_at > start) continue;
    if (best == pending_.end() || it->frame.id < best->frame.id ||
        (it->frame.id == best->frame.id && it->seq < best->seq)) {
      best = it;
    }
  }
  Pending p = *best;
  pending_.erase(best);
  ++nodes_[p.node].attempts;
  in_flight_ = InFlight{p, start, start + frame_time_ns(p.frame.dlc)};
}

void InProcessBus::enter_bus_off(NodeId id, Nanos at) {
  nodes_[id].off_since = at;
  nodes_[id].credited_sequences = 0;
  pending_.erase(std::remove_if(pending_.begin(), pending_.end(),
                                [id](const Pending& p) { return p.node == id; }),
                 pending_.end());
}

void InProcessBus::complete() {
  const InFlight f = *in_flight_;
  in_flight_.reset();
  event_time_ = f.end;
  Node& tx = nodes_[f.p.node];

  FrameFault fault = fault_hook_ ? fault_hook_(f.p.node, f.p.frame, f.start) : FrameFault{};
  if (tx.forced_tx_errors > 0) {
    fault.tx_error = true;
    if (tx.forced_tx_errors != kForever) --tx.forced_tx_errors;
  }

  Nanos busy_until = f.end;
  if (fault.tx_error) {
    tx.fc.tx_error();
    for (NodeId i = 0; i < nodes_.size(); ++i) {
      if (i != f.p.node && nodes_[i].fc.state() != NodeState::BusOff) nodes_[i].fc.rx_error();
    }
    busy_until = f.end + bits_to_ns(kErrorFrameBits);
    if (tx.fc.state() == NodeState::BusOff) {
      enter_bus_off(f.p.node, busy_until);
    } else {
      pending_.push_back(f.p);  // retransmit, same queue position (seq) as before
    }
  } else {
    tx.fc.tx_success();
    for (NodeId i = 0; i < nodes_.size(); ++i) {
      if (i != f.p.node && nodes_[i].fc.state() != NodeState::BusOff) nodes_[i].fc.rx_success();
    }
    if (!fault.drop) {
      deliveries_.emplace(std::make_pair(f.end + std::max<Nanos>(0, fault.extra_latency),
                                         delivery_seq_++),
                          Delivery{f.p.frame, f.p.node});
    }
  }
  std::uint32_t gap_bits = kInterframeBits;
  if (tx.fc.state() == NodeState::ErrorPassive) gap_bits += kSuspendBits;
  free_at_ = busy_until + bits_to_ns(gap_bits);
}

void InProcessBus::deliver_next() {
  const auto it = deliveries_.begin();
  const Nanos when = it->first.first;
  const Delivery d = it->second;
  deliveries_.erase(it);
  event_time_ = when;
  for (const auto& tap : taps_) tap(d.frame, when);
  for (NodeId i = 0; i < nodes_.size(); ++i) {
    if (i == d.sender || nodes_[i].fc.state() == NodeState::BusOff) continue;
    if (nodes_[i].on_receive) nodes_[i].on_receive(d.frame, when);
  }
}

void InProcessBus::update_recovery(Nanos now) {
  const Nanos seq_ns = bits_to_ns(11);
  for (auto& n : nodes_) {
    if (!n.off_since) continue;
    const auto seqs = static_cast<std::uint64_t>(std::max<Nanos>(0, now - *n.off_since) / seq_ns);
    n.fc.observe_recessive_sequences(seqs - n.credited_sequences);
    n.credited_sequences = seqs;
    if (n.fc.recover()) {
      n.off_since.reset();
      n.credited_sequences = 0;
    }
  }
}

}  // namespace sil
