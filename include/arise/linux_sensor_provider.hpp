#pragma once

#include "arise/telemetry.hpp"
#include "arise/sensors/sensor_provider.hpp"
#include <string>
#include <memory>

namespace arise {

class LinuxSensorProvider : public ISensorProvider {
public:
    LinuxSensorProvider();
    explicit LinuxSensorProvider(std::string sysfs_root);

    std::optional<double> read_temperature() override;
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override;
    std::optional<bool> read_throttle_status() override;
    std::string get_metadata() const override;
    bool has_temperature_sensor() const override;

private:
    sensors::UniversalSensorProvider universal_provider_;
};

} // namespace arise

