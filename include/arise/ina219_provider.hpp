#pragma once
#include "arise/linux_sensor_provider.hpp"
#include <string>

namespace arise {

class INA219Provider : public ISensorProvider {
public:
    INA219Provider();
    ~INA219Provider() override;

    std::optional<double> read_temperature() override { return std::nullopt; } // Fallback to sysfs in telemetry or ignored
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override { return std::nullopt; }
    std::optional<bool> read_throttle_status() override { return std::nullopt; }
    std::string get_metadata() const override;

private:
    int i2c_fd_{-1};
    bool is_available_{false};
};

} // namespace arise
