#include "arise/linux_sensor_provider.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>
#include <iostream>
#include <chrono>
#include <cstdio>

namespace arise {

LinuxSensorProvider::LinuxSensorProvider() {
    // 1. Probe for thermal zone dynamically
    if (std::filesystem::exists("/sys/class/thermal")) {
        for (const auto& entry : std::filesystem::directory_iterator("/sys/class/thermal")) {
            std::string p = entry.path().string();
            if (p.find("thermal_zone") != std::string::npos && file_exists(p + "/temp")) {
                thermal_zone_path_ = p + "/temp";
                break;
            }
        }
    }

    // 2. Probe for CPU Frequency
    if (file_exists("/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq")) {
        cpu_freq_path_ = "/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq";
    }

    // 3. Detect if on Raspberry Pi
    if (file_exists("/usr/bin/vcgencmd")) {
        is_raspberry_pi_ = true;
    } else {
        auto model = read_file_content("/proc/device-tree/model");
        if (model && model->find("Raspberry Pi") != std::string::npos) {
            is_raspberry_pi_ = true;
        }
    }

    // 4. Probe for INA219/INA3221 (Common sysfs hwmon paths)
    // In a production system we'd iterate over /sys/class/hwmon/hwmon*/name
    // Here we hardcode some typical paths for demonstration/testing.
    std::vector<std::string> possible_hwmon = {
        "/sys/class/hwmon/hwmon0/power1_input",
        "/sys/class/hwmon/hwmon1/power1_input",
        "/sys/class/hwmon/hwmon2/power1_input"
    };
    for (const auto& path : possible_hwmon) {
        if (file_exists(path)) {
            power_sensor_path_ = path;
            break;
        }
    }
}

bool LinuxSensorProvider::file_exists(const std::string& path) const {
    return std::filesystem::exists(path);
}

std::optional<std::string> LinuxSensorProvider::read_file_content(const std::string& path) const {
    std::ifstream file(path);
    if (!file.is_open()) return std::nullopt;
    std::string content;
    std::getline(file, content);
    return content;
}

std::optional<double> LinuxSensorProvider::read_temperature() {
    if (!thermal_zone_path_.empty()) {
        auto content = read_file_content(thermal_zone_path_);
        if (content) {
            try {
                // sysfs temp is in millidegrees Celsius
                double temp = std::stod(*content) / 1000.0;
                return temp;
            } catch (...) {
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

std::optional<double> LinuxSensorProvider::read_power() {
    if (!power_sensor_path_.empty()) {
        auto content = read_file_content(power_sensor_path_);
        if (content) {
            try {
                // hwmon power is usually microwatts
                double power = std::stod(*content) / 1000000.0;
                return power;
            } catch (...) {
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

std::optional<double> LinuxSensorProvider::read_cpu_freq() {
    if (!cpu_freq_path_.empty()) {
        auto content = read_file_content(cpu_freq_path_);
        if (content) {
            try {
                // cpufreq is in kHz
                double freq = std::stod(*content) / 1000.0;
                return freq;
            } catch (...) {
                return std::nullopt;
            }
        }
    }
    return std::nullopt;
}

std::optional<bool> LinuxSensorProvider::read_throttle_status() {
    if (is_raspberry_pi_) {
        static auto last_check = std::chrono::steady_clock::now() - std::chrono::seconds(10);
        static std::optional<bool> cached_status = std::nullopt;
        
        auto now = std::chrono::steady_clock::now();
        if (now - last_check < std::chrono::seconds(1)) {
            return cached_status;
        }
        last_check = now;
        
        FILE* fp = popen("vcgencmd get_throttled", "r");
        if (!fp) return cached_status;
        char buffer[128];
        if (fgets(buffer, sizeof(buffer), fp) != nullptr) {
            std::string output(buffer);
            auto pos = output.find("throttled=0x");
            if (pos != std::string::npos) {
                try {
                    int flags = std::stoi(output.substr(pos + 12), nullptr, 16);
                    // Bit 0 = currently throttled, Bit 16 = has throttled since last read
                    cached_status = ((flags & 0x1) != 0) || ((flags & 0x10000) != 0);
                } catch (...) {
                    // parsing error, keep cached or nullopt
                }
            }
        }
        pclose(fp);
        return cached_status;
    }
    return std::nullopt;
}

std::string LinuxSensorProvider::get_metadata() const {
    std::string meta = "LinuxSensorProvider";
    if (is_raspberry_pi_) meta += " (Raspberry Pi)";
    if (!power_sensor_path_.empty()) meta += " (I2C Power)";
    return meta;
}

bool LinuxSensorProvider::has_temperature_sensor() const {
    return !thermal_zone_path_.empty();
}

} // namespace arise
