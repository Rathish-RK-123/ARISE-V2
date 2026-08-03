#include <arise/phase1.hpp>
#include <gtest/gtest.h>
TEST(PhaseOne, InfrastructureModules) { arise::ConfigurationManager config; ASSERT_TRUE(config.set("workers", std::int64_t{4})); EXPECT_EQ(std::get<std::int64_t>(config.get("workers").value()),4); arise::EventBus<int> bus; int total{}; auto subscription=bus.subscribe([&total](int value){total+=value;}); bus.publish(3); EXPECT_EQ(total,3); EXPECT_EQ(arise::utility::to_lower("ARISE"),"arise"); }
