#include "sil/socketcan_bus.hpp"

#include <linux/can.h>
#include <linux/can/raw.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace sil {

SocketCanBus::SocketCanBus(const std::string& interface_name) {
  if (interface_name.size() >= IFNAMSIZ) throw std::invalid_argument("interface name too long");
  fd_ = ::socket(PF_CAN, SOCK_RAW | SOCK_NONBLOCK, CAN_RAW);
  if (fd_ < 0) throw std::system_error(errno, std::generic_category(), "socket(PF_CAN)");

  ifreq ifr{};
  std::memcpy(ifr.ifr_name, interface_name.data(), interface_name.size());
  if (::ioctl(fd_, SIOCGIFINDEX, &ifr) < 0) {
    const int e = errno;
    ::close(fd_);
    throw std::system_error(e, std::generic_category(), "SIOCGIFINDEX " + interface_name);
  }
  sockaddr_can addr{};
  addr.can_family = AF_CAN;
  addr.can_ifindex = ifr.ifr_ifindex;
  if (::bind(fd_, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) < 0) {
    const int e = errno;
    ::close(fd_);
    throw std::system_error(e, std::generic_category(), "bind " + interface_name);
  }
}

SocketCanBus::~SocketCanBus() {
  if (fd_ >= 0) ::close(fd_);
}

NodeId SocketCanBus::attach(std::string, RxHandler on_receive) {
  handlers_.push_back(std::move(on_receive));
  return handlers_.size() - 1;
}

bool SocketCanBus::transmit(NodeId node, const CanFrame& frame, Nanos) {
  if (node >= handlers_.size()) throw std::out_of_range("unknown node");
  if (frame.id > kMaxStandardId || frame.dlc > 8) throw std::invalid_argument("bad frame");
  can_frame cf{};
  cf.can_id = frame.id;
  cf.can_dlc = frame.dlc;
  std::memcpy(cf.data, frame.data.data(), frame.dlc);
  return ::write(fd_, &cf, sizeof cf) == static_cast<ssize_t>(sizeof cf);
}

void SocketCanBus::poll(Nanos now) {
  for (;;) {
    can_frame cf{};
    const ssize_t n = ::read(fd_, &cf, sizeof cf);
    if (n != static_cast<ssize_t>(sizeof cf)) return;  // EAGAIN or nothing more to read
    CanFrame f;
    f.id = cf.can_id & CAN_SFF_MASK;
    f.dlc = cf.can_dlc > 8 ? 8 : cf.can_dlc;
    std::memcpy(f.data.data(), cf.data, f.dlc);
    for (const auto& tap : taps_) tap(f, now);
    for (const auto& h : handlers_) {
      if (h) h(f, now);
    }
  }
}

}  // namespace sil
