#include "arise/linux_sensor_provider.hpp"

namespace arise {

LinuxSensorProvider::LinuxSensorProvider() : universal_provider_("/sys") {}

LinuxSensorProvider::LinuxSensorProvider(std::string sysfs_root)
    : universal_provider_(std::move(sysfs_root)) {}

std::optional<double> LinuxSensorProvider::read_temperature() {
    return universal_provider_.read_temperature();
}

std::optional<double> LinuxSensorProvider::read_power() {
    return universal_provider_.read_power();
}

std::optional<double> LinuxSensorProvider::read_cpu_freq() {
    return universal_provider_.read_cpu_freq();
}

std::optional<bool> LinuxSensorProvider::read_throttle_status() {
    return universal_provider_.read_throttle_status();
}

std::string LinuxSensorProvider::get_metadata() const {
    return universal_provider_.get_metadata();
}

bool LinuxSensorProvider::has_temperature_sensor() const {
    return universal_provider_.has_temperature_sensor();
}

} // namespace arise

