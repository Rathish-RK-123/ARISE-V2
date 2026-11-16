#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace arise::hardware {

enum class AcceleratorKind { Cpu, Gpu, Npu, Unknown };
enum class CapabilityState { Detected, Available, Controllable, Unavailable, Unknown };

[[nodiscard]] std::string to_string(AcceleratorKind kind);
[[nodiscard]] std::string to_string(CapabilityState state);

struct AcceleratorInfo {
    AcceleratorKind kind{AcceleratorKind::Unknown};
    std::string identifier;
    std::filesystem::path sysfs_path;
    std::string vendor;
    // Discovery is not execution-provider validation. This remains false
    // until a backend reports the target as selected and exercised.
    bool execution_verified{false};
};

struct CpuCapabilities {
    std::string architecture;
    std::string vendor;
    std::string model_name;
    uint32_t logical_cores{0};
    uint32_t physical_cores{0};
    std::vector<std::string> simd_features;
    double cur_freq_mhz{0.0};
    double max_freq_mhz{0.0};
    std::string governor;
    bool cpufreq_controllable{false};
};

struct GpuCapabilities {
    bool detected{false};
    std::string name;
    std::string vendor;
    std::string pci_id;
    std::string driver;
    std::filesystem::path device_node;
    uint64_t vram_bytes{0};
    CapabilityState state{CapabilityState::Unknown};
};

struct NpuCapabilities {
    bool detected{false};
    std::string name;
    std::string vendor;
    std::string device_type;
    std::filesystem::path sysfs_path;
    std::filesystem::path device_node;
    CapabilityState state{CapabilityState::Unknown};
};

struct MemoryCapabilities {
    uint64_t total_ram_bytes{0};
    uint64_t available_ram_bytes{0};
    uint64_t total_swap_bytes{0};
    uint64_t available_swap_bytes{0};
    uint64_t cgroup_limit_bytes{0};
    bool memory_controllable{false};
};

struct ThermalCapabilities {
    uint32_t num_thermal_zones{0};
    uint32_t num_hwmon_sensors{0};
    std::string primary_zone_name;
    double current_temp_c{0.0};
    bool has_power_sensor{false};
    std::string power_sensor_source;
    CapabilityState state{CapabilityState::Unknown};
};

struct KernelCapabilities {
    bool cgroup_v2_mounted{false};
    bool systemd_delegated{false};
    bool cpu_controller_available{false};
    bool memory_controller_available{false};
    bool pids_controller_available{false};
    std::string cgroup_path;
};

struct SystemHardwareInventory {
    CpuCapabilities cpu;
    GpuCapabilities gpu;
    NpuCapabilities npu;
    MemoryCapabilities memory;
    ThermalCapabilities thermal;
    KernelCapabilities kernel;
    std::vector<AcceleratorInfo> accelerators;

    [[nodiscard]] std::string to_json() const;
};

// Linux sysfs inventory only. It does not load drivers, create contexts, or
// infer accelerator capabilities from a device name.
class LinuxAcceleratorInventory final {
public:
    static std::vector<AcceleratorInfo> discover(const std::filesystem::path& sysfs_root = "/sys");
};

class HardwareDiscoveryManager final {
public:
    static SystemHardwareInventory discover(const std::filesystem::path& sysfs_root = "/sys",
                                             const std::filesystem::path& proc_root = "/proc");
};

} // namespace arise::hardware
