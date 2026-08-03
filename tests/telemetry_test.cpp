#include "arise/telemetry.hpp"
#include <gtest/gtest.h>
#include <gmock/gmock.h>
#include <chrono>
#include <thread>

using namespace arise;
using ::testing::Return;
using ::testing::NiceMock;

namespace {
class MockSensorProvider : public ISensorProvider {
public:
    MOCK_METHOD(std::optional<double>, read_temperature, (), (override));
    MOCK_METHOD(std::optional<double>, read_power, (), (override));
    MOCK_METHOD(std::optional<double>, read_cpu_freq, (), (override));
    MOCK_METHOD(std::optional<bool>, read_throttle_status, (), (override));
    MOCK_METHOD(std::string, get_metadata, (), (const, override));
};
}

class TelemetryTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::warning);
        auto mock = std::make_unique<NiceMock<MockSensorProvider>>();
        mock_provider_ = mock.get();
        
        ON_CALL(*mock_provider_, get_metadata()).WillByDefault(Return("MockProvider"));
        
        engine_ = std::make_unique<TelemetryEngine>(std::move(mock), logger_);
    }

    void TearDown() override {
        engine_->stop();
    }

    std::shared_ptr<Logger> logger_;
    MockSensorProvider* mock_provider_;
    std::unique_ptr<TelemetryEngine> engine_;
};

TEST_F(TelemetryTest, NormalSnapshot) {
    EXPECT_CALL(*mock_provider_, read_temperature()).WillRepeatedly(Return(45.5));
    EXPECT_CALL(*mock_provider_, read_power()).WillRepeatedly(Return(5.2));
    EXPECT_CALL(*mock_provider_, read_cpu_freq()).WillRepeatedly(Return(1500.0));
    EXPECT_CALL(*mock_provider_, read_throttle_status()).WillRepeatedly(Return(false));

    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // Wait for at least one tick

    auto snap = engine_->get_latest_snapshot();
    EXPECT_TRUE(snap.is_healthy);
    EXPECT_DOUBLE_EQ(snap.current_temp_c, 45.5);
    EXPECT_DOUBLE_EQ(snap.current_power_w, 5.2);
    EXPECT_DOUBLE_EQ(snap.cpu_freq_mhz, 1500.0);
    EXPECT_FALSE(snap.is_throttled);
}

TEST_F(TelemetryTest, MissingTemperature) {
    EXPECT_CALL(*mock_provider_, read_temperature()).WillRepeatedly(Return(std::nullopt));
    EXPECT_CALL(*mock_provider_, read_power()).WillRepeatedly(Return(5.2));
    EXPECT_CALL(*mock_provider_, read_cpu_freq()).WillRepeatedly(Return(1500.0));
    EXPECT_CALL(*mock_provider_, read_throttle_status()).WillRepeatedly(Return(false));

    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    auto snap = engine_->get_latest_snapshot();
    EXPECT_FALSE(snap.is_healthy); // Should mark unhealthy
    EXPECT_DOUBLE_EQ(snap.current_temp_c, 0.0); // Default to 0
    EXPECT_DOUBLE_EQ(snap.current_power_w, 5.2);
}

TEST_F(TelemetryTest, MissingPower) {
    EXPECT_CALL(*mock_provider_, read_temperature()).WillRepeatedly(Return(45.5));
    EXPECT_CALL(*mock_provider_, read_power()).WillRepeatedly(Return(std::nullopt));
    EXPECT_CALL(*mock_provider_, read_cpu_freq()).WillRepeatedly(Return(1500.0));
    EXPECT_CALL(*mock_provider_, read_throttle_status()).WillRepeatedly(Return(false));

    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    auto snap = engine_->get_latest_snapshot();
    EXPECT_FALSE(snap.is_healthy);
    EXPECT_DOUBLE_EQ(snap.current_temp_c, 45.5);
    EXPECT_DOUBLE_EQ(snap.current_power_w, 0.0);
}

TEST_F(TelemetryTest, ThrottleDetection) {
    EXPECT_CALL(*mock_provider_, read_temperature()).WillRepeatedly(Return(80.0));
    EXPECT_CALL(*mock_provider_, read_power()).WillRepeatedly(Return(6.0));
    EXPECT_CALL(*mock_provider_, read_cpu_freq()).WillRepeatedly(Return(600.0));
    EXPECT_CALL(*mock_provider_, read_throttle_status()).WillRepeatedly(Return(true));

    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    auto snap = engine_->get_latest_snapshot();
    EXPECT_TRUE(snap.is_healthy);
    EXPECT_TRUE(snap.is_throttled);
}

TEST_F(TelemetryTest, CleanStopStartBehavior) {
    EXPECT_CALL(*mock_provider_, read_temperature()).WillRepeatedly(Return(45.5));
    EXPECT_CALL(*mock_provider_, read_power()).WillRepeatedly(Return(5.2));
    EXPECT_CALL(*mock_provider_, read_cpu_freq()).WillRepeatedly(Return(1500.0));
    
    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto snap1 = engine_->get_latest_snapshot();
    EXPECT_TRUE(snap1.is_healthy);

    engine_->stop();
    // After stopping, snapshot should remain the same
    auto snap2 = engine_->get_latest_snapshot();
    EXPECT_EQ(snap1.timestamp, snap2.timestamp);
    
    // Start again
    engine_->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    auto snap3 = engine_->get_latest_snapshot();
    EXPECT_NE(snap2.timestamp, snap3.timestamp);
}
