#include <arise/version.hpp>

#include <gtest/gtest.h>

TEST(Version, IsDefined) {
  EXPECT_FALSE(arise::version.empty());
}
