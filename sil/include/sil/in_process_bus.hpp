#pragma once
// Event-driven virtual CAN bus, driven by simulated time.
//
// Timing model
//  - A frame's length is the worst case with bit stuffing (Davis et al., 2007):
//      bits = 8n + 44 + floor((34 + 8n - 1) / 4)       (standard ID, n data bytes)
//    i.e. SOF..EOF including the CRC and ACK fields, plus the maximum number of
//    stuff bits over the 34 + 8n stuffable bits. n = 8 gives 132 bits. Real
//    frames are shorter on average; the worst case keeps latency pessimistic and
//    deterministic. Receivers get the frame at the end of those bits.
//  - After each frame the bus is held for a 3-bit interframe space, plus an
//    8-bit suspend-transmission time if the sender is error-passive.
//  - A failed attempt occupies the full frame length plus a 20-bit error frame
//    (6 flag + 6 superposed + 8 delimiter, worst case), and the sender retries.
//  - bit time = 1e9 / bitrate, computed as bits * 1e9 / bitrate in integers.
//
// Arbitration: when the bus goes idle, every frame queued by then competes and
// the lowest ID wins; equal IDs go to whichever was queued first. A frame
// already on the wire is never preempted. A frame whose start time equals the time
// the bus was last advanced to is not started yet (others may still queue at that
// same instant); it starts, with its true start time, on the next advance. Per node, pending frames are not
// FIFO: like a multi-mailbox controller the lowest ID goes out first.
//
// Fault confinement: every node has a FaultConfinement. A failed transmit is
// +8 TEC for the sender and +1 REC for every other connected node; a good frame
// is -1 on both sides. A bus-off node is disconnected: it cannot transmit, it
// drops its queued frames, it hears nothing. It recovers once 128 * 11 bit times
// have elapsed on the simulated bus (the recessive-bit rule modeled as time).
//
// Re-entrancy: a receive handler may call transmit() with the delivery time.
//
// Fault-injection hooks (for Phase B): set_fault_hook (per attempt: drop,
// force a transmit error, delay delivery) and force_tx_errors (per node).

#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "sil/bus.hpp"
#include "sil/fault_confinement.hpp"

namespace sil {

struct InProcessBusConfig {
  std::uint32_t bitrate = 500'000;  // bit/s
};

struct FrameFault {
  bool drop = false;        // transmitted fine (sender sees success) but nobody receives it
  bool tx_error = false;    // this attempt fails as a transmit error and is retried
  Nanos extra_latency = 0;  // delivery happens this much later than the end of frame
};

class InProcessBus final : public Bus {
 public:
  static constexpr std::uint32_t kInterframeBits = 3;
  static constexpr std::uint32_t kSuspendBits = 8;
  static constexpr std::uint32_t kErrorFrameBits = 20;
  static constexpr unsigned kForever = std::numeric_limits<unsigned>::max();

  // Called when an attempt finishes, before its outcome is applied.
  using FaultHook = std::function<FrameFault(NodeId sender, const CanFrame&, Nanos tx_start)>;

  InProcessBus() : InProcessBus(InProcessBusConfig{}) {}
  explicit InProcessBus(InProcessBusConfig config);

  NodeId attach(std::string name, RxHandler on_receive) override;
  bool transmit(NodeId node, const CanFrame& frame, Nanos now) override;
  void poll(Nanos now) override;
  void add_tap(RxHandler tap) override { taps_.push_back(std::move(tap)); }

  void set_fault_hook(FaultHook hook) { fault_hook_ = std::move(hook); }
  // The node's next `count` transmit attempts fail (kForever: until cleared with 0).
  void force_tx_errors(NodeId node, unsigned count);

  static std::uint32_t frame_bits(std::uint8_t dlc);  // worst case, no interframe space
  Nanos bits_to_ns(std::uint64_t bits) const;
  Nanos frame_time_ns(std::uint8_t dlc) const { return bits_to_ns(frame_bits(dlc)); }

  const FaultConfinement& confinement(NodeId node) const { return nodes_.at(node).fc; }
  std::optional<Nanos> bus_off_since(NodeId node) const { return nodes_.at(node).off_since; }
  std::uint64_t attempts(NodeId node) const { return nodes_.at(node).attempts; }

 private:
  struct Pending {
    CanFrame frame;
    NodeId node;
    Nanos queued_at;
    std::uint64_t seq;
  };
  struct InFlight {
    Pending p;
    Nanos start;
    Nanos end;
  };
  struct Node {
    std::string name;
    RxHandler on_receive;
    FaultConfinement fc;
    unsigned forced_tx_errors = 0;
    std::optional<Nanos> off_since;
    std::uint64_t credited_sequences = 0;
    std::uint64_t attempts = 0;
  };
  struct Delivery {
    CanFrame frame;
    NodeId sender;
  };

  static constexpr Nanos kNever = std::numeric_limits<Nanos>::max();

  void advance_to(Nanos t);
  Nanos arbitration_start() const;
  void start_next();
  void complete();
  void deliver_next();
  void update_recovery(Nanos now);
  void enter_bus_off(NodeId id, Nanos at);

  InProcessBusConfig config_;
  std::vector<Node> nodes_;
  std::vector<RxHandler> taps_;
  std::vector<Pending> pending_;
  std::optional<InFlight> in_flight_;
  std::map<std::pair<Nanos, std::uint64_t>, Delivery> deliveries_;
  FaultHook fault_hook_;
  Nanos now_ = 0;
  Nanos event_time_ = 0;
  Nanos free_at_ = 0;
  std::uint64_t seq_ = 0;
  std::uint64_t delivery_seq_ = 0;
  bool in_advance_ = false;
};

}  // namespace sil
