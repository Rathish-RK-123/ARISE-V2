#include "arise/sensors/sensor_provider.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <cstdio>

namespace fs = std::filesystem;

namespace arise {
namespace sensors {

// Helper functions for sysfs reading
namespace {
std::string read_string_file(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    if (f >> s) return s;
    return "";
}

double read_double_file(const std::string& path, double divisor = 1000.0) {
    std::ifstream f(path);
    long v = 0;
    if (f >> v) return static_cast<double>(v) / divisor;
    return -999.0;
}
} // anonymous namespace

// --- SysfsThermalZoneProvider ---
SysfsThermalZoneProvider::SysfsThermalZoneProvider(std::string sysfs_root)
    : sysfs_root_(std::move(sysfs_root)) {
    discover();
}

void SysfsThermalZoneProvider::set_sysfs_root(const std::string& sysfs_root) {
    sysfs_root_ = sysfs_root;
    discover();
}

void SysfsThermalZoneProvider::discover() {
    temp_sensor_path_.clear();
    std::string thermal_dir = sysfs_root_ + "/class/thermal";
    if (!fs::exists(thermal_dir)) return;

    struct Candidate {
        std::string path;
        std::string name;
        double value;
    };
    std::vector<Candidate> candidates;

    for (const auto& entry : fs::directory_iterator(thermal_dir)) {
        std::string path = entry.path().string();
        if (path.find("thermal_zone") != std::string::npos) {
            std::string type = read_string_file(path + "/type");
            double val = read_double_file(path + "/temp");
            // Not temperatures: Jetson's PMIC-Die reports a fixed 100 C, and
            // thermal-fan-est is a fan-control estimate.
            if (type == "PMIC-Die" || type == "thermal-fan-est") continue;
            if (val > -900.0) {
                candidates.push_back({path + "/temp", type, val});
            }
        }
    }

    std::vector<std::string> known_names = {"cpu-thermal", "cpu-therm", "CPU-therm", "GPU-therm", "x86_pkg_temp", "soc_thermal", "coretemp", "k10temp", "bcm2835_thermal", "k10temp-Tctl"};
    if (!candidates.empty()) {
        Candidate best = candidates[0];
        bool found_known = false;
        for (const auto& c : candidates) {
            bool matches = std::any_of(known_names.begin(), known_names.end(), [&](const std::string& n) {
                return c.name == n || c.name.find(n) != std::string::npos;
            });
            if (matches && !found_known) {
                best = c;
                found_known = true;
            } else if (matches && found_known && c.value > best.value) {
                best = c;
            } else if (!found_known && c.value > best.value) {
                best = c;
            }
        }
        temp_sensor_path_ = best.path;
        name_ = "SysfsThermalZone (" + best.name + ")";
        std::cout << "[ARISE Discovery] Selected Sysfs thermal zone: " << best.name << " at " << best.path << "\n";
    }
}

std::optional<double> SysfsThermalZoneProvider::read_temperature() {
    if (temp_sensor_path_.empty()) return std::nullopt;
    double val = read_double_file(temp_sensor_path_, 1000.0);
    if (val <= -900.0) return std::nullopt;
    return val;
}

// --- HwmonThermalProvider ---
HwmonThermalProvider::HwmonThermalProvider(std::string sysfs_root)
    : sysfs_root_(std::move(sysfs_root)) {
    discover();
}

void HwmonThermalProvider::set_sysfs_root(const std::string& sysfs_root) {
    sysfs_root_ = sysfs_root;
    discover();
}

void HwmonThermalProvider::discover() {
    temp_sensor_path_.clear();
    std::string hwmon_dir = sysfs_root_ + "/class/hwmon";
    if (!fs::exists(hwmon_dir)) return;

    for (const auto& entry : fs::directory_iterator(hwmon_dir)) {
        std::string path = entry.path().string();
        if (path.find("hwmon") != std::string::npos) {
            std::string name = read_string_file(path + "/name");
            for (const auto& f_entry : fs::directory_iterator(path)) {
                std::string f_path = f_entry.path().string();
                if (f_path.find("temp") != std::string::npos && f_path.find("_input") != std::string::npos) {
                    double val = read_double_file(f_path);
                    if (val > -900.0) {
                        temp_sensor_path_ = f_path;
                        name_ = "HwmonThermal (" + name + ")";
                        std::cout << "[ARISE Discovery] Selected Hwmon temp sensor: " << name << " at " << f_path << "\n";
                        return;
                    }
                }
            }
        }
    }
}

std::optional<double> HwmonThermalProvider::read_temperature() {
    if (temp_sensor_path_.empty()) return std::nullopt;
    double val = read_double_file(temp_sensor_path_, 1000.0);
    if (val <= -900.0) return std::nullopt;
    return val;
}

// --- VcgencmdThermalProvider (Optional Raspberry Pi Provider) ---
VcgencmdThermalProvider::VcgencmdThermalProvider() {
    available_ = fs::exists("/usr/bin/vcgencmd");
}

std::optional<double> VcgencmdThermalProvider::read_temperature() {
    if (!available_) return std::nullopt;
    FILE* fp = popen("vcgencmd measure_temp", "r");
    if (!fp) return std::nullopt;
    char buffer[128];
    std::optional<double> result = std::nullopt;
    if (fgets(buffer, sizeof(buffer), fp) != nullptr) {
        std::string output(buffer);
        auto pos = output.find("temp=");
        if (pos != std::string::npos) {
            try {
                result = std::stod(output.substr(pos + 5));
            } catch (...) {}
        }
    }
    pclose(fp);
    return result;
}

std::optional<bool> VcgencmdThermalProvider::read_throttle_status() {
    if (!available_) return std::nullopt;
    FILE* fp = popen("vcgencmd get_throttled", "r");
    if (!fp) return std::nullopt;
    char buffer[128];
    std::optional<bool> cached_status = std::nullopt;
    if (fgets(buffer, sizeof(buffer), fp) != nullptr) {
        std::string output(buffer);
        auto pos = output.find("throttled=0x");
        if (pos != std::string::npos) {
            try {
                int flags = std::stoi(output.substr(pos + 12), nullptr, 16);
                cached_status = ((flags & 0x1) != 0) || ((flags & 0x10000) != 0);
            } catch (...) {}
        }
    }
    pclose(fp);
    return cached_status;
}

// --- HwmonPowerProvider ---
HwmonPowerProvider::HwmonPowerProvider(std::string sysfs_root)
    : sysfs_root_(std::move(sysfs_root)) {
    discover();
}

void HwmonPowerProvider::set_sysfs_root(const std::string& sysfs_root) {
    sysfs_root_ = sysfs_root;
    discover();
}

void HwmonPowerProvider::discover() {
    power_sensor_path_.clear();
    std::string hwmon_dir = sysfs_root_ + "/class/hwmon";
    if (!fs::exists(hwmon_dir)) return;

    for (const auto& entry : fs::directory_iterator(hwmon_dir)) {
        std::string path = entry.path().string();
        if (path.find("hwmon") != std::string::npos) {
            std::string p1 = path + "/power1_input";
            if (fs::exists(p1)) {
                power_sensor_path_ = p1;
                name_ = "HwmonPower (" + p1 + ")";
                std::cout << "[ARISE Discovery] Selected Hwmon power sensor: " << p1 << "\n";
                return;
            }
        }
    }
}

std::optional<double> HwmonPowerProvider::read_power() {
    if (power_sensor_path_.empty()) return std::nullopt;
    // hwmon power1_input is microwatts
    double val = read_double_file(power_sensor_path_, 1000000.0);
    if (val <= -900.0) return std::nullopt;
    return val;
}

// --- INA219CapabilityProvider ---
INA219CapabilityProvider::INA219CapabilityProvider() {
    available_ = fs::exists("/dev/i2c-1") || fs::exists("/sys/bus/i2c/devices/1-0040");
}

std::optional<double> INA219CapabilityProvider::read_power() {
    return std::nullopt;
}

// --- INA3221CapabilityProvider ---
INA3221CapabilityProvider::INA3221CapabilityProvider() {
    available_ = fs::exists("/sys/bus/i2c/devices/1-0040/hwmon");
}

std::optional<double> INA3221CapabilityProvider::read_power() {
    return std::nullopt;
}

// --- CpufreqSysfsProvider ---
CpufreqSysfsProvider::CpufreqSysfsProvider(std::string sysfs_root)
    : sysfs_root_(std::move(sysfs_root)) {
    discover();
}

void CpufreqSysfsProvider::set_sysfs_root(const std::string& sysfs_root) {
    sysfs_root_ = sysfs_root;
    discover();
}

void CpufreqSysfsProvider::discover() {
    freq_sensor_path_.clear();
    std::string cpu_dir = sysfs_root_ + "/devices/system/cpu";
    if (!fs::exists(cpu_dir)) return;

    for (const auto& entry : fs::directory_iterator(cpu_dir)) {
        std::string path = entry.path().string();
        if (path.find("cpu") != std::string::npos) {
            std::string freq_file = path + "/cpufreq/scaling_cur_freq";
            if (fs::exists(freq_file)) {
                freq_sensor_path_ = freq_file;
                name_ = "CpufreqSysfs (" + freq_file + ")";
                std::cout << "[ARISE Discovery] Selected CPU freq sensor: " << freq_file << "\n";
                break;
            }
        }
    }
}

std::optional<double> CpufreqSysfsProvider::read_cpu_freq() {
    if (freq_sensor_path_.empty()) return std::nullopt;
    // scaling_cur_freq is kHz -> MHz
    double val = read_double_file(freq_sensor_path_, 1000.0);
    if (val <= -900.0) return std::nullopt;
    return val;
}

// --- UniversalSensorProvider ---
UniversalSensorProvider::UniversalSensorProvider() : sysfs_root_("/sys") {
    discover_sensors();
}

UniversalSensorProvider::UniversalSensorProvider(std::string sysfs_root) : sysfs_root_(std::move(sysfs_root)) {
    discover_sensors();
}

void UniversalSensorProvider::set_sysfs_root(const std::string& root) {
    sysfs_root_ = root;
    discover_sensors();
}

void UniversalSensorProvider::register_thermal_provider(std::unique_ptr<IThermalProvider> provider) {
    if (provider) thermal_providers_.push_back(std::move(provider));
}

void UniversalSensorProvider::register_power_provider(std::unique_ptr<IPowerProvider> provider) {
    if (provider) power_providers_.push_back(std::move(provider));
}

void UniversalSensorProvider::register_cpufreq_provider(std::unique_ptr<ICpufreqProvider> provider) {
    if (provider) cpufreq_providers_.push_back(std::move(provider));
}

void UniversalSensorProvider::discover_sensors() {
    thermal_providers_.clear();
    power_providers_.clear();
    cpufreq_providers_.clear();

    // 1. Thermal Capability Providers
    auto sysfs_thermal = std::make_unique<SysfsThermalZoneProvider>(sysfs_root_);
    if (sysfs_thermal->is_available()) {
        thermal_providers_.push_back(std::move(sysfs_thermal));
    }

    auto hwmon_thermal = std::make_unique<HwmonThermalProvider>(sysfs_root_);
    if (hwmon_thermal->is_available()) {
        thermal_providers_.push_back(std::move(hwmon_thermal));
    }

    // vcgencmd reports on the host it runs on, so it must not stand in for a
    // sensor missing from a redirected sysfs tree.
    vcgencmd_provider_ = sysfs_root_ == "/sys" ? std::make_shared<VcgencmdThermalProvider>() : nullptr;
    if (vcgencmd_provider_ && vcgencmd_provider_->is_available()) {
        // Registered as optional thermal capability provider
        thermal_providers_.push_back(std::make_unique<VcgencmdThermalProvider>());
    }

    // 2. Power Capability Providers
    auto hwmon_power = std::make_unique<HwmonPowerProvider>(sysfs_root_);
    if (hwmon_power->is_available()) {
        power_providers_.push_back(std::move(hwmon_power));
    }
    auto ina219 = std::make_unique<INA219CapabilityProvider>();
    if (ina219->is_available()) {
        power_providers_.push_back(std::move(ina219));
    }
    auto ina3221 = std::make_unique<INA3221CapabilityProvider>();
    if (ina3221->is_available()) {
        power_providers_.push_back(std::move(ina3221));
    }

    // 3. CPU Freq Capability Providers
    auto cpufreq = std::make_unique<CpufreqSysfsProvider>(sysfs_root_);
    if (cpufreq->is_available()) {
        cpufreq_providers_.push_back(std::move(cpufreq));
    }
}

std::optional<double> UniversalSensorProvider::read_temperature() {
    for (auto& p : thermal_providers_) {
        if (auto val = p->read_temperature()) return val;
    }
    return std::nullopt;
}

std::optional<double> UniversalSensorProvider::read_power() {
    for (auto& p : power_providers_) {
        if (auto val = p->read_power()) return val;
    }
    return std::nullopt;
}

std::optional<double> UniversalSensorProvider::read_cpu_freq() {
    for (auto& p : cpufreq_providers_) {
        if (auto val = p->read_cpu_freq()) return val;
    }
    return std::nullopt;
}

std::optional<bool> UniversalSensorProvider::read_throttle_status() {
    if (vcgencmd_provider_ && vcgencmd_provider_->is_available()) {
        return vcgencmd_provider_->read_throttle_status();
    }
    return std::nullopt;
}

std::string UniversalSensorProvider::get_metadata() const {
    std::string meta = "Capability-Typed Sensors [";
    meta += "THERMAL: " + std::string(thermal_providers_.empty() ? "NONE (UNAVAILABLE)" : thermal_providers_[0]->get_name());
    meta += ", POWER: " + std::string(power_providers_.empty() ? "NONE (UNAVAILABLE)" : power_providers_[0]->get_name());
    meta += ", CPU_FREQ: " + std::string(cpufreq_providers_.empty() ? "NONE (UNAVAILABLE)" : cpufreq_providers_[0]->get_name());
    meta += "]";
    return meta;
}

bool UniversalSensorProvider::has_temperature_sensor() const {
    return !thermal_providers_.empty();
}

// --- CompositeSensorProvider ---
CompositeSensorProvider::CompositeSensorProvider() {}

void CompositeSensorProvider::add_provider(std::unique_ptr<ISensorProvider> provider) {
    if (provider) {
        providers_.push_back(std::move(provider));
    }
}

std::optional<double> CompositeSensorProvider::read_temperature() {
    for (auto& p : providers_) {
        if (auto val = p->read_temperature()) return val;
    }
    return std::nullopt;
}

std::optional<double> CompositeSensorProvider::read_power() {
    for (auto& p : providers_) {
        if (auto val = p->read_power()) return val;
    }
    return std::nullopt;
}

std::optional<double> CompositeSensorProvider::read_cpu_freq() {
    for (auto& p : providers_) {
        if (auto val = p->read_cpu_freq()) return val;
    }
    return std::nullopt;
}

std::optional<bool> CompositeSensorProvider::read_throttle_status() {
    for (auto& p : providers_) {
        if (auto val = p->read_throttle_status()) return val;
    }
    return std::nullopt;
}

std::string CompositeSensorProvider::get_metadata() const {
    std::string meta;
    for (auto& p : providers_) {
        meta += p->get_metadata() + " | ";
    }
    return meta;
}

bool CompositeSensorProvider::has_temperature_sensor() const {
    for (const auto& p : providers_) {
        if (p->has_temperature_sensor()) return true;
    }
    return false;
}

} // namespace sensors
} // namespace arise
