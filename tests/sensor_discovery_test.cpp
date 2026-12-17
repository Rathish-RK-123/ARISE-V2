#include <unistd.h>
#include <gtest/gtest.h>
#include "arise/sensors/sensor_provider.hpp"
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace arise::sensors;

class SensorDiscoveryTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_root_ = fs::temp_directory_path() / "arise_sensor_test_XXXXXX";
        // Simple way to make unique temp dir since mkdtemp needs mutable char array
        test_root_ = fs::temp_directory_path() / ("arise_sensor_test_" + std::to_string(::getpid()) + "_" + std::to_string(std::rand()));
        fs::create_directories(test_root_);
    }

    void TearDown() override {
        fs::remove_all(test_root_);
    }

    void write_file(const std::string& sub_path, const std::string& content) {
        fs::path p = test_root_ / sub_path;
        fs::create_directories(p.parent_path());
        std::ofstream f(p);
        f << content;
    }

    fs::path test_root_;
};

TEST_F(SensorDiscoveryTest, NonRPiThermalZoneLayout) {
    // Simulate non-RPi where zone0 is acpitz and zone1 is x86_pkg_temp
    write_file("class/thermal/thermal_zone0/type", "acpitz\n");
    write_file("class/thermal/thermal_zone0/temp", "35000\n");

    write_file("class/thermal/thermal_zone1/type", "x86_pkg_temp\n");
    write_file("class/thermal/thermal_zone1/temp", "42000\n"); // We want this one

    write_file("devices/system/cpu/cpu1/cpufreq/scaling_cur_freq", "2400000\n");

    UniversalSensorProvider provider;
    provider.set_sysfs_root(test_root_.string());

    auto temp = provider.read_temperature();
    ASSERT_TRUE(temp.has_value());
    EXPECT_DOUBLE_EQ(temp.value(), 42.0); // Selected x86_pkg_temp

    auto freq = provider.read_cpu_freq();
    ASSERT_TRUE(freq.has_value());
    EXPECT_DOUBLE_EQ(freq.value(), 2400.0);
    
    EXPECT_TRUE(provider.get_metadata().find("x86_pkg_temp") != std::string::npos);
}

TEST_F(SensorDiscoveryTest, HwmonOnlySystem) {
    // Simulate system with no thermal_zone, only hwmon
    write_file("class/hwmon/hwmon0/name", "nvme\n");
    write_file("class/hwmon/hwmon0/temp1_input", "40000\n");
    write_file("class/hwmon/hwmon0/temp1_label", "Composite\n");

    write_file("class/hwmon/hwmon1/name", "coretemp\n"); // Expected known name
    write_file("class/hwmon/hwmon1/temp1_input", "55000\n");
    write_file("class/hwmon/hwmon1/temp1_label", "Package id 0\n");

    UniversalSensorProvider provider;
    provider.set_sysfs_root(test_root_.string());

    auto temp = provider.read_temperature();
    ASSERT_TRUE(temp.has_value());
    EXPECT_DOUBLE_EQ(temp.value(), 55.0); // Selected coretemp

    EXPECT_TRUE(provider.get_metadata().find("coretemp") != std::string::npos);
}

TEST_F(SensorDiscoveryTest, ZeroSensors) {
    // Empty directory, no sensors
    UniversalSensorProvider provider;
    provider.set_sysfs_root(test_root_.string());

    auto temp = provider.read_temperature();
    EXPECT_FALSE(temp.has_value());

    auto freq = provider.read_cpu_freq();
    EXPECT_FALSE(freq.has_value());

    EXPECT_TRUE(provider.get_metadata().find("NONE") != std::string::npos);
}

TEST_F(SensorDiscoveryTest, FallbackToHighestReading) {
    // No known names, should pick the highest temp
    write_file("class/thermal/thermal_zone0/type", "unknown1\n");
    write_file("class/thermal/thermal_zone0/temp", "30000\n");

    write_file("class/thermal/thermal_zone1/type", "unknown2\n");
    write_file("class/thermal/thermal_zone1/temp", "60000\n"); // Highest

    write_file("class/thermal/thermal_zone2/type", "unknown3\n");
    write_file("class/thermal/thermal_zone2/temp", "40000\n");

    UniversalSensorProvider provider;
    provider.set_sysfs_root(test_root_.string());

    auto temp = provider.read_temperature();
    ASSERT_TRUE(temp.has_value());
    EXPECT_DOUBLE_EQ(temp.value(), 60.0);
}
