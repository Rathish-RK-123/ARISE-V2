#pragma once
#include <optional>
#include <string>
#include <vector>
#include <memory>

namespace arise {
namespace sensors {

// Universal interface for all sensor providers
class ISensorProvider {
public:
    virtual ~ISensorProvider() = default;

    virtual std::optional<double> read_temperature() = 0;
    virtual std::optional<double> read_power() = 0;
    virtual std::optional<double> read_cpu_freq() = 0;
    virtual std::optional<bool> read_throttle_status() = 0;
    virtual std::string get_metadata() const = 0;

    // Returns true if a thermal sensor was discovered / is available.
    virtual bool has_temperature_sensor() const { return true; }
};

// Universal Tier: Relies solely on standard Linux sysfs / cgroup v2
// Works on any Linux kernel with CONFIG_THERMAL enabled
class UniversalSensorProvider : public ISensorProvider {
public:
    UniversalSensorProvider();
    
    std::optional<double> read_temperature() override;
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override;
    std::optional<bool> read_throttle_status() override;
    std::string get_metadata() const override { return metadata_; }
    bool has_temperature_sensor() const override { return !temp_sensor_path_.empty(); }

    // For testing overrides
    void set_sysfs_root(const std::string& root) {
        sysfs_root_ = root;
        discover_sensors();
    }

private:
    void discover_sensors();
    
    std::string temp_sensor_path_;
    std::string freq_sensor_path_;
    std::string metadata_ = "Universal Sysfs Sensor";
    std::string sysfs_root_ = "/sys";
};

// Composite provider that queries vendor plugins first, then falls back to Universal
class CompositeSensorProvider : public ISensorProvider {
public:
    CompositeSensorProvider();

    void add_provider(std::unique_ptr<ISensorProvider> provider);

    std::optional<double> read_temperature() override;
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override;
    std::optional<bool> read_throttle_status() override;
    std::string get_metadata() const override;
    bool has_temperature_sensor() const override;

private:
    std::vector<std::unique_ptr<ISensorProvider>> providers_;
};

} // namespace sensors
} // namespace arise
