#pragma once
// Linux only. A Bus over a raw SocketCAN socket (vcan0 or a real interface).
// Not used in deterministic runs. All nodes attached to one SocketCanBus share
// one socket, so they do not hear each other's frames (the kernel does not echo
// a socket's own transmissions); use one SocketCanBus per process instead.
// Timestamps given to handlers are the `now` passed to poll().

#include <string>
#include <vector>

#include "sil/bus.hpp"

namespace sil {

class SocketCanBus final : public Bus {
 public:
  explicit SocketCanBus(const std::string& interface_name);  // throws std::system_error
  ~SocketCanBus() override;
  SocketCanBus(const SocketCanBus&) = delete;
  SocketCanBus& operator=(const SocketCanBus&) = delete;

  NodeId attach(std::string name, RxHandler on_receive) override;
  bool transmit(NodeId node, const CanFrame& frame, Nanos now) override;
  void poll(Nanos now) override;  // drains the socket without blocking
  void add_tap(RxHandler tap) override { taps_.push_back(std::move(tap)); }

 private:
  int fd_ = -1;
  std::vector<RxHandler> handlers_;
  std::vector<RxHandler> taps_;
};

}  // namespace sil
