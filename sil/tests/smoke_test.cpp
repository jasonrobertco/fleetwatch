#include <gtest/gtest.h>

#include <string>

#include "sil/version.hpp"

TEST(Smoke, LibraryLinksAndReportsVersion) {
  EXPECT_EQ(std::string(sil::version()), "0.1.0");
}
