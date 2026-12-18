#include "arise/hardware/accelerator_inventory.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <thread>
#include <sys/utsname.h>

namespace arise::hardware {
namespace {

std::string read_first_line(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::string value;
    if (input.is_open()) {
        std::getline(input, value);
    }
    // Trim whitespace/newlines
    const auto start = value.find_first_not_of(" \t\n\r");
    if (start == std::string::npos) return "";
    const auto end = value.find_last_not_of(" \t\n\r");
    return value.substr(start, end - start + 1);
}

bool starts_with_digits_after(const std::string& value, const std::string& prefix) {
    if (!value.starts_with(prefix) || value.size() == prefix.size()) return false;
    return std::all_of(value.begin() + static_cast<std::ptrdiff_t>(prefix.size()), value.end(), [](unsigned char character) {
        return std::isdigit(character) != 0;
    });
}

void append_platform_npus(const std::filesystem::path& root, std::vector<AcceleratorInfo>* output) {
    const auto devices = root / "bus/platform/devices";
    std::error_code error;
    if (!std::filesystem::is_directory(devices, error) || error) return;
    for (const auto& entry : std::filesystem::directory_iterator(devices, error)) {
        if (error) return;
        std::string identifier = entry.path().filename().string();
        std::string lower = identifier;
        std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char character) {
            return static_cast<char>(std::tolower(character));
        });
        if (lower.find("npu") == std::string::npos && lower.find("neural") == std::string::npos && lower.find("tpu") == std::string::npos) continue;
        output->push_back({AcceleratorKind::Npu, identifier, entry.path(), read_first_line(entry.path() / "vendor"), false});
    }
}

uint64_t parse_meminfo_kb(const std::filesystem::path& proc_root, const std::string& key) {
    std::ifstream file(proc_root / "meminfo");
    if (!file.is_open()) return 0;
    std::string line;
    while (std::getline(file, line)) {
        if (line.rfind(key, 0) == 0) {
            std::istringstream ss(line.substr(key.size()));
            uint64_t value_kb = 0;
            if (ss >> value_kb) {
                return value_kb * 1024;
            }
        }
    }
    return 0;
}

std::vector<std::string> extract_simd_flags(const std::string& flags_line) {
    std::vector<std::string> simd;
    std::istringstream ss(flags_line);
    std::string token;
    while (ss >> token) {
        std::transform(token.begin(), token.end(), token.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (token == "neon" || token == "avx" || token == "avx2" || token == "avx512f" ||
            token == "fma" || token == "sse4_2" || token == "sse4_1" || token == "ssse3" ||
            token == "vnnv" || token == "vnni" || token == "sve" || token == "sve2" ||
            token == "vfpv4" || token == "asimd") {
            if (std::find(simd.begin(), simd.end(), token) == simd.end()) {
                simd.push_back(token);
            }
        }
    }
    return simd;
}

} // namespace

std::string to_string(AcceleratorKind kind) {
    switch (kind) {
        case AcceleratorKind::Cpu: return "cpu";
        case AcceleratorKind::Gpu: return "gpu";
        case AcceleratorKind::Npu: return "npu";
        case AcceleratorKind::Unknown: return "unknown";
    }
    return "unknown";
}

std::string to_string(CapabilityState state) {
    switch (state) {
        case CapabilityState::Detected: return "detected";
        case CapabilityState::Available: return "available";
        case CapabilityState::Controllable: return "controllable";
        case CapabilityState::Unavailable: return "unavailable";
        case CapabilityState::Unknown: return "unknown";
    }
    return "unknown";
}

std::string SystemHardwareInventory::to_json() const {
    std::ostringstream ss;
    ss << "{\n"
       << "  \"cpu\": {\n"
       << "    \"architecture\": \"" << cpu.architecture << "\",\n"
       << "    \"vendor\": \"" << cpu.vendor << "\",\n"
       << "    \"model_name\": \"" << cpu.model_name << "\",\n"
       << "    \"logical_cores\": " << cpu.logical_cores << ",\n"
       << "    \"physical_cores\": " << cpu.physical_cores << ",\n"
       << "    \"cur_freq_mhz\": " << cpu.cur_freq_mhz << ",\n"
       << "    \"max_freq_mhz\": " << cpu.max_freq_mhz << ",\n"
       << "    \"governor\": \"" << cpu.governor << "\",\n"
       << "    \"cpufreq_controllable\": " << (cpu.cpufreq_controllable ? "true" : "false") << "\n"
       << "  },\n"
       << "  \"gpu\": {\n"
       << "    \"detected\": " << (gpu.detected ? "true" : "false") << ",\n"
       << "    \"name\": \"" << gpu.name << "\",\n"
       << "    \"vendor\": \"" << gpu.vendor << "\",\n"
       << "    \"driver\": \"" << gpu.driver << "\",\n"
       << "    \"state\": \"" << to_string(gpu.state) << "\"\n"
       << "  },\n"
       << "  \"npu\": {\n"
       << "    \"detected\": " << (npu.detected ? "true" : "false") << ",\n"
       << "    \"name\": \"" << npu.name << "\",\n"
       << "    \"vendor\": \"" << npu.vendor << "\",\n"
       << "    \"state\": \"" << to_string(npu.state) << "\"\n"
       << "  },\n"
       << "  \"memory\": {\n"
       << "    \"total_ram_bytes\": " << memory.total_ram_bytes << ",\n"
       << "    \"available_ram_bytes\": " << memory.available_ram_bytes << ",\n"
       << "    \"cgroup_limit_bytes\": " << memory.cgroup_limit_bytes << ",\n"
       << "    \"memory_controllable\": " << (memory.memory_controllable ? "true" : "false") << "\n"
       << "  },\n"
       << "  \"thermal\": {\n"
       << "    \"num_thermal_zones\": " << thermal.num_thermal_zones << ",\n"
       << "    \"primary_zone_name\": \"" << thermal.primary_zone_name << "\",\n"
       << "    \"current_temp_c\": " << thermal.current_temp_c << ",\n"
       << "    \"has_power_sensor\": " << (thermal.has_power_sensor ? "true" : "false") << ",\n"
       << "    \"state\": \"" << to_string(thermal.state) << "\"\n"
       << "  },\n"
       << "  \"kernel\": {\n"
       << "    \"cgroup_v2_mounted\": " << (kernel.cgroup_v2_mounted ? "true" : "false") << ",\n"
       << "    \"systemd_delegated\": " << (kernel.systemd_delegated ? "true" : "false") << ",\n"
       << "    \"cpu_controller_available\": " << (kernel.cpu_controller_available ? "true" : "false") << ",\n"
       << "    \"memory_controller_available\": " << (kernel.memory_controller_available ? "true" : "false") << "\n"
       << "  }\n"
       << "}\n";
    return ss.str();
}

std::vector<AcceleratorInfo> LinuxAcceleratorInventory::discover(const std::filesystem::path& sysfs_root) {
    std::vector<AcceleratorInfo> result;
    std::error_code error;
    const auto cpu_root = sysfs_root / "devices/system/cpu";
    if (std::filesystem::is_directory(cpu_root, error) && !error) {
        result.push_back({AcceleratorKind::Cpu, "linux-cpu-" + std::to_string(std::thread::hardware_concurrency()), cpu_root, "", false});
    }

    const auto drm_root = sysfs_root / "class/drm";
    if (std::filesystem::is_directory(drm_root, error) && !error) {
        for (const auto& entry : std::filesystem::directory_iterator(drm_root, error)) {
            if (error) break;
            const std::string name = entry.path().filename().string();
            if (!starts_with_digits_after(name, "card")) continue;
            const auto device = entry.path() / "device";
            if (!std::filesystem::exists(device, error) || error) continue;
            result.push_back({AcceleratorKind::Gpu, name, device, read_first_line(device / "vendor"), false});
        }
    }

    const auto accel_root = sysfs_root / "class/accel";
    if (std::filesystem::is_directory(accel_root, error) && !error) {
        for (const auto& entry : std::filesystem::directory_iterator(accel_root, error)) {
            if (error) break;
            result.push_back({AcceleratorKind::Npu, entry.path().filename().string(), entry.path(), read_first_line(entry.path() / "device/vendor"), false});
        }
    }
    append_platform_npus(sysfs_root, &result);
    return result;
}

SystemHardwareInventory HardwareDiscoveryManager::discover(const std::filesystem::path& sysfs_root,
                                                           const std::filesystem::path& proc_root) {
    SystemHardwareInventory inv;
    inv.accelerators = LinuxAcceleratorInventory::discover(sysfs_root);

    // CPU Discovery
    struct utsname buffer{};
    if (uname(&buffer) == 0) {
        inv.cpu.architecture = buffer.machine;
    } else {
        inv.cpu.architecture = "unknown";
    }
    inv.cpu.logical_cores = static_cast<uint32_t>(std::thread::hardware_concurrency());

    std::ifstream cpuinfo(proc_root / "cpuinfo");
    if (cpuinfo.is_open()) {
        std::string line;
        while (std::getline(cpuinfo, line)) {
            if (line.rfind("vendor_id", 0) == 0 || line.rfind("CPU implementer", 0) == 0) {
                const auto pos = line.find(':');
                if (pos != std::string::npos && inv.cpu.vendor.empty()) {
                    inv.cpu.vendor = read_first_line(proc_root / "cpuinfo"); // fallback line parsing
                    std::string raw = line.substr(pos + 1);
                    const auto start = raw.find_first_not_of(" \t");
                    inv.cpu.vendor = (start != std::string::npos) ? raw.substr(start) : raw;
                }
            } else if (line.rfind("model name", 0) == 0 || line.rfind("Model", 0) == 0 || line.rfind("Hardware", 0) == 0) {
                const auto pos = line.find(':');
                if (pos != std::string::npos && inv.cpu.model_name.empty()) {
                    std::string raw = line.substr(pos + 1);
                    const auto start = raw.find_first_not_of(" \t");
                    inv.cpu.model_name = (start != std::string::npos) ? raw.substr(start) : raw;
                }
            } else if (line.rfind("flags", 0) == 0 || line.rfind("Features", 0) == 0) {
                const auto pos = line.find(':');
                if (pos != std::string::npos && inv.cpu.simd_features.empty()) {
                    inv.cpu.simd_features = extract_simd_flags(line.substr(pos + 1));
                }
            }
        }
    }
    if (inv.cpu.vendor.empty()) inv.cpu.vendor = "generic-linux";
    if (inv.cpu.model_name.empty()) inv.cpu.model_name = "Generic CPU";

    // Freq discovery
    const auto cpu0_freq = sysfs_root / "devices/system/cpu/cpu0/cpufreq";
    std::error_code ec;
    if (std::filesystem::is_directory(cpu0_freq, ec) && !ec) {
        std::string cur_str = read_first_line(cpu0_freq / "scaling_cur_freq");
        std::string max_str = read_first_line(cpu0_freq / "scaling_max_freq");
        if (!cur_str.empty()) inv.cpu.cur_freq_mhz = std::atof(cur_str.c_str()) / 1000.0;
        if (!max_str.empty()) inv.cpu.max_freq_mhz = std::atof(max_str.c_str()) / 1000.0;
        inv.cpu.governor = read_first_line(cpu0_freq / "scaling_governor");
        inv.cpu.cpufreq_controllable = std::filesystem::exists(cpu0_freq / "scaling_governor", ec);
    }

    // GPU Discovery
    for (const auto& acc : inv.accelerators) {
        if (acc.kind == AcceleratorKind::Gpu) {
            inv.gpu.detected = true;
            inv.gpu.name = acc.identifier;
            inv.gpu.vendor = acc.vendor.empty() ? "unknown" : acc.vendor;
            inv.gpu.state = CapabilityState::Detected;

            std::filesystem::path dev_node = "/dev/dri/" + acc.identifier;
            // /dev belongs to the host; it says nothing about a redirected sysfs tree.
            if (sysfs_root == "/sys" && std::filesystem::exists(dev_node, ec)) {
                inv.gpu.device_node = dev_node;
                inv.gpu.state = CapabilityState::Available;
            }
            break;
        }
    }

    // NPU Discovery
    for (const auto& acc : inv.accelerators) {
        if (acc.kind == AcceleratorKind::Npu) {
            inv.npu.detected = true;
            inv.npu.name = acc.identifier;
            inv.npu.vendor = acc.vendor.empty() ? "unknown" : acc.vendor;
            inv.npu.sysfs_path = acc.sysfs_path;
            inv.npu.state = CapabilityState::Detected;

            std::filesystem::path dev_node = "/dev/accel/" + acc.identifier;
            // /dev belongs to the host; it says nothing about a redirected sysfs tree.
            if (sysfs_root == "/sys" && std::filesystem::exists(dev_node, ec)) {
                inv.npu.device_node = dev_node;
                inv.npu.state = CapabilityState::Available;
            }
            break;
        }
    }

    // Memory Discovery
    inv.memory.total_ram_bytes = parse_meminfo_kb(proc_root, "MemTotal:");
    inv.memory.available_ram_bytes = parse_meminfo_kb(proc_root, "MemAvailable:");
    if (inv.memory.available_ram_bytes == 0) {
        inv.memory.available_ram_bytes = parse_meminfo_kb(proc_root, "MemFree:");
    }
    inv.memory.total_swap_bytes = parse_meminfo_kb(proc_root, "SwapTotal:");
    inv.memory.available_swap_bytes = parse_meminfo_kb(proc_root, "SwapFree:");

    // Thermal Discovery
    const auto thermal_dir = sysfs_root / "class/thermal";
    if (std::filesystem::is_directory(thermal_dir, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(thermal_dir, ec)) {
            if (ec) break;
            const std::string name = entry.path().filename().string();
            if (name.find("thermal_zone") == 0) {
                inv.thermal.num_thermal_zones++;
                if (inv.thermal.primary_zone_name.empty()) {
                    inv.thermal.primary_zone_name = read_first_line(entry.path() / "type");
                    std::string temp_str = read_first_line(entry.path() / "temp");
                    if (!temp_str.empty()) {
                        double temp_val = std::atof(temp_str.c_str());
                        inv.thermal.current_temp_c = temp_val > 1000.0 ? temp_val / 1000.0 : temp_val;
                    }
                }
            }
        }
    }
    const auto hwmon_dir = sysfs_root / "class/hwmon";
    if (std::filesystem::is_directory(hwmon_dir, ec) && !ec) {
        for (const auto& entry : std::filesystem::directory_iterator(hwmon_dir, ec)) {
            if (ec) break;
            if (entry.path().filename().string().find("hwmon") == 0) {
                inv.thermal.num_hwmon_sensors++;
            }
        }
    }
    if (inv.thermal.num_thermal_zones > 0 || inv.thermal.num_hwmon_sensors > 0) {
        inv.thermal.state = CapabilityState::Available;
    }

    // Kernel / Cgroup v2 Discovery
    std::filesystem::path cgroup_controllers = sysfs_root / "fs/cgroup/cgroup.controllers";
    if (std::filesystem::exists(cgroup_controllers, ec) && !ec) {
        inv.kernel.cgroup_v2_mounted = true;
        std::string controllers = read_first_line(cgroup_controllers);
        inv.kernel.cpu_controller_available = controllers.find("cpu") != std::string::npos;
        inv.kernel.memory_controller_available = controllers.find("memory") != std::string::npos;
        inv.kernel.pids_controller_available = controllers.find("pids") != std::string::npos;
    }

    return inv;
}

} // namespace arise::hardware
