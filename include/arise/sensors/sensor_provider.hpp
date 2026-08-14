#pragma once
#include "arise/telemetry.hpp"
#include <optional>
#include <string>
#include <vector>
#include <memory>

namespace arise {
namespace sensors {

using ISensorProvider = arise::ISensorProvider;

// Capability Interface: Thermal
class IThermalProvider {
public:
    virtual ~IThermalProvider() = default;
    virtual std::optional<double> read_temperature() = 0;
    virtual std::string get_name() const = 0;
    virtual bool is_available() const = 0;
};

// Capability Interface: Power
class IPowerProvider {
public:
    virtual ~IPowerProvider() = default;
    virtual std::optional<double> read_power() = 0;
    virtual std::string get_name() const = 0;
    virtual bool is_available() const = 0;
};

// Capability Interface: CPU Frequency
class ICpufreqProvider {
public:
    virtual ~ICpufreqProvider() = default;
    virtual std::optional<double> read_cpu_freq() = 0;
    virtual std::string get_name() const = 0;
    virtual bool is_available() const = 0;
};

// Concrete Capability Provider: Sysfs Thermal Zone
class SysfsThermalZoneProvider : public IThermalProvider {
public:
    explicit SysfsThermalZoneProvider(std::string sysfs_root = "/sys");
    std::optional<double> read_temperature() override;
    std::string get_name() const override { return name_; }
    bool is_available() const override { return !temp_sensor_path_.empty(); }

    void set_sysfs_root(const std::string& sysfs_root);
    std::string get_path() const { return temp_sensor_path_; }

private:
    void discover();
    std::string sysfs_root_;
    std::string temp_sensor_path_;
    std::string name_{"SysfsThermalZone"};
};

// Concrete Capability Provider: Hwmon Thermal
class HwmonThermalProvider : public IThermalProvider {
public:
    explicit HwmonThermalProvider(std::string sysfs_root = "/sys");
    std::optional<double> read_temperature() override;
    std::string get_name() const override { return name_; }
    bool is_available() const override { return !temp_sensor_path_.empty(); }

    void set_sysfs_root(const std::string& sysfs_root);

private:
    void discover();
    std::string sysfs_root_;
    std::string temp_sensor_path_;
    std::string name_{"HwmonThermal"};
};

// Concrete Capability Provider: Vcgencmd Thermal (Raspberry Pi optional provider)
class VcgencmdThermalProvider : public IThermalProvider {
public:
    VcgencmdThermalProvider();
    std::optional<double> read_temperature() override;
    std::string get_name() const override { return "VcgencmdThermal (Raspberry Pi)"; }
    bool is_available() const override { return available_; }
    std::optional<bool> read_throttle_status();

private:
    bool available_{false};
};

// Concrete Capability Provider: Hwmon Power
class HwmonPowerProvider : public IPowerProvider {
public:
    explicit HwmonPowerProvider(std::string sysfs_root = "/sys");
    std::optional<double> read_power() override;
    std::string get_name() const override { return name_; }
    bool is_available() const override { return !power_sensor_path_.empty(); }

    void set_sysfs_root(const std::string& sysfs_root);

private:
    void discover();
    std::string sysfs_root_;
    std::string power_sensor_path_;
    std::string name_{"HwmonPower"};
};

// Concrete Capability Provider: INA219 Power
class INA219CapabilityProvider : public IPowerProvider {
public:
    INA219CapabilityProvider();
    std::optional<double> read_power() override;
    std::string get_name() const override { return "INA219Power"; }
    bool is_available() const override { return available_; }

private:
    bool available_{false};
    std::string i2c_bus_;
};

// Concrete Capability Provider: INA3221 Power
class INA3221CapabilityProvider : public IPowerProvider {
public:
    INA3221CapabilityProvider();
    std::optional<double> read_power() override;
    std::string get_name() const override { return "INA3221Power"; }
    bool is_available() const override { return available_; }

private:
    bool available_{false};
};

// Concrete Capability Provider: Cpufreq Sysfs
class CpufreqSysfsProvider : public ICpufreqProvider {
public:
    explicit CpufreqSysfsProvider(std::string sysfs_root = "/sys");
    std::optional<double> read_cpu_freq() override;
    std::string get_name() const override { return name_; }
    bool is_available() const override { return !freq_sensor_path_.empty(); }

    void set_sysfs_root(const std::string& sysfs_root);

private:
    void discover();
    std::string sysfs_root_;
    std::string freq_sensor_path_;
    std::string name_{"CpufreqSysfs"};
};

// Universal Tier: Aggregates capability registries cleanly
class UniversalSensorProvider : public ISensorProvider {
public:
    UniversalSensorProvider();
    explicit UniversalSensorProvider(std::string sysfs_root);
    
    std::optional<double> read_temperature() override;
    std::optional<double> read_power() override;
    std::optional<double> read_cpu_freq() override;
    std::optional<bool> read_throttle_status() override;
    std::string get_metadata() const override;
    bool has_temperature_sensor() const override;

    // For testing overrides & dynamic sysfs root setting
    void set_sysfs_root(const std::string& root);

    // Registration API for capability providers
    void register_thermal_provider(std::unique_ptr<IThermalProvider> provider);
    void register_power_provider(std::unique_ptr<IPowerProvider> provider);
    void register_cpufreq_provider(std::unique_ptr<ICpufreqProvider> provider);

private:
    void discover_sensors();
    
    std::string sysfs_root_{"/sys"};
    std::vector<std::unique_ptr<IThermalProvider>> thermal_providers_;
    std::vector<std::unique_ptr<IPowerProvider>> power_providers_;
    std::vector<std::unique_ptr<ICpufreqProvider>> cpufreq_providers_;
    std::shared_ptr<VcgencmdThermalProvider> vcgencmd_provider_;
};

// Composite provider that queries multiple ISensorProviders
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

