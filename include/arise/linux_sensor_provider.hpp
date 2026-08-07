#pragma once

#include "arise/telemetry.hpp"
#include <string>

namespace arise {

class LinuxSensorProvider : public ISensorProvider {
public:
    LinuxSensorProvider();

    std::optional<double> read_temperature() override;
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override;
    std::optional<bool> read_throttle_status() override;
    std::string get_metadata() const override;
    bool has_temperature_sensor() const override;

private:
    std::string thermal_zone_path_;
    std::string cpu_freq_path_;
    std::string power_sensor_path_;
    bool is_raspberry_pi_{false};

    // Helper to probe files during initialization
    bool file_exists(const std::string& path) const;
    std::optional<std::string> read_file_content(const std::string& path) const;
};

} // namespace arise
