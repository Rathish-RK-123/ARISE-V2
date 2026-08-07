#include "arise/sensors/sensor_provider.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <iostream>
#include <algorithm>

namespace fs = std::filesystem;

namespace arise {
namespace sensors {

UniversalSensorProvider::UniversalSensorProvider() {
    discover_sensors();
}

void UniversalSensorProvider::discover_sensors() {
    struct Candidate {
        std::string path;
        std::string name;
        double value;
    };
    std::vector<Candidate> temp_candidates;

    auto read_string = [](const std::string& path) -> std::string {
        std::ifstream f(path);
        std::string s;
        if (f >> s) return s;
        return "";
    };

    auto read_double = [](const std::string& path) -> double {
        std::ifstream f(path);
        long v = 0;
        if (f >> v) return static_cast<double>(v) / 1000.0;
        return -999.0;
    };

    // 1. Scan thermal_zones
    std::string thermal_dir = sysfs_root_ + "/class/thermal";
    if (fs::exists(thermal_dir)) {
        for (const auto& entry : fs::directory_iterator(thermal_dir)) {
            std::string path = entry.path().string();
            if (path.find("thermal_zone") != std::string::npos) {
                std::string type = read_string(path + "/type");
                double val = read_double(path + "/temp");
                if (val > -900.0) {
                    temp_candidates.push_back({path + "/temp", type, val});
                }
            }
        }
    }

    // 2. Scan hwmon
    std::string hwmon_dir = sysfs_root_ + "/class/hwmon";
    if (fs::exists(hwmon_dir)) {
        for (const auto& entry : fs::directory_iterator(hwmon_dir)) {
            std::string path = entry.path().string();
            if (path.find("hwmon") != std::string::npos) {
                std::string name = read_string(path + "/name");
                // Check all temp inputs
                for (const auto& f_entry : fs::directory_iterator(path)) {
                    std::string f_path = f_entry.path().string();
                    if (f_path.find("temp") != std::string::npos && f_path.find("_input") != std::string::npos) {
                        double val = read_double(f_path);
                        if (val > -900.0) {
                            std::string label = read_string(f_path.substr(0, f_path.find("_input")) + "_label");
                            std::string full_name = label.empty() ? name : name + "-" + label;
                            temp_candidates.push_back({f_path, full_name, val});
                        }
                    }
                }
            }
        }
    }

    std::vector<std::string> known_names = {"cpu-thermal", "x86_pkg_temp", "soc_thermal", "coretemp", "k10temp", "bcm2835_thermal", "k10temp-Tctl"};
    
    temp_sensor_path_ = "";
    if (!temp_candidates.empty()) {
        Candidate best = temp_candidates[0];
        bool found_known = false;
        
        for (const auto& c : temp_candidates) {
            bool matches = std::any_of(known_names.begin(), known_names.end(), [&](const std::string& n) {
                return c.name == n || c.name.find(n) != std::string::npos;
            });
            
            if (matches && !found_known) {
                best = c;
                found_known = true;
            } else if (matches && found_known && c.value > best.value) {
                best = c;
            } else if (!found_known && c.value > best.value) {
                best = c; // Fallback to highest
            }
        }
        temp_sensor_path_ = best.path;
        metadata_ = "Sysfs Temp: " + best.name + " (" + best.path + ")";
        std::cout << "[ARISE Discovery] Selected temperature sensor: " << best.name << " at " << best.path << "\n";
    } else {
        std::cout << "[ARISE Discovery] No temperature sensors found.\n";
        metadata_ = "Sysfs Temp: NONE";
    }

    // 3. Scan cpufreq
    freq_sensor_path_ = "";
    std::string cpu_dir = sysfs_root_ + "/devices/system/cpu";
    if (fs::exists(cpu_dir)) {
        for (const auto& entry : fs::directory_iterator(cpu_dir)) {
            std::string path = entry.path().string();
            if (path.find("cpu") != std::string::npos) {
                std::string freq_file = path + "/cpufreq/scaling_cur_freq";
                if (fs::exists(freq_file)) {
                    freq_sensor_path_ = freq_file;
                    std::cout << "[ARISE Discovery] Selected CPU freq sensor: " << freq_file << "\n";
                    break;
                }
            }
        }
    }
    if (freq_sensor_path_.empty()) {
        std::cout << "[ARISE Discovery] No CPU freq sensors found.\n";
    }
}

std::optional<double> UniversalSensorProvider::read_temperature() {
    if (temp_sensor_path_.empty()) return std::nullopt;
    std::ifstream file(temp_sensor_path_);
    if (!file.is_open()) return std::nullopt;
    long millidegrees = 0;
    if (file >> millidegrees) return static_cast<double>(millidegrees) / 1000.0;
    return std::nullopt;
}

std::optional<double> UniversalSensorProvider::read_power() {
    // Basic RAPL or fallback reading (stubbed)
    return std::nullopt;
}

std::optional<double> UniversalSensorProvider::read_cpu_freq() {
    if (freq_sensor_path_.empty()) return std::nullopt;
    std::ifstream file(freq_sensor_path_);
    if (!file.is_open()) return std::nullopt;
    long freq = 0;
    if (file >> freq) return static_cast<double>(freq) / 1000.0;
    return std::nullopt;
}

std::optional<bool> UniversalSensorProvider::read_throttle_status() {
    return std::nullopt; // Hard to determine generically without vendor tools
}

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
