#include <gtest/gtest.h>

#ifdef SIL_HAVE_SOCKETCAN
#include <system_error>

#include "sil/socketcan_bus.hpp"

// Needs no CAN hardware: an interface that does not exist must fail cleanly,
// whether the kernel lacks PF_CAN or merely the interface.
TEST(SocketCanBus, MissingInterfaceThrowsSystemError) {
  EXPECT_THROW(sil::SocketCanBus("sil-no-such-if"), std::system_error);
}
#else
TEST(SocketCanBus, NotBuiltOnThisPlatform) { GTEST_SKIP() << "SocketCAN is Linux only"; }
#endif
