#pragma once
// What a CAN bus looks like to the ECU, the plant model and the harness.

#include <functional>
#include <string>

#include "sil/can_frame.hpp"
#include "sil/clock.hpp"

namespace sil {

using NodeId = std::size_t;

class Bus {
 public:
  // Called with the frame and the time it was delivered to the receiver.
  using RxHandler = std::function<void(const CanFrame&, Nanos)>;

  virtual ~Bus() = default;
  virtual NodeId attach(std::string name, RxHandler on_receive) = 0;
  // Queue a frame at time `now`. False means the node may not transmit (bus-off).
  virtual bool transmit(NodeId node, const CanFrame& frame, Nanos now) = 0;
  // Let the bus process everything up to `now` (deliveries, completed frames).
  virtual void poll(Nanos now) = 0;
  // Observer of every frame delivered on the bus, for logging.
  virtual void add_tap(RxHandler tap) = 0;
};

}  // namespace sil
