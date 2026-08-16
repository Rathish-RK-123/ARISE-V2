#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace arise::hardware {

enum class AcceleratorKind { Cpu, Gpu, Npu, Unknown };

[[nodiscard]] std::string to_string(AcceleratorKind kind);

struct AcceleratorInfo {
    AcceleratorKind kind{AcceleratorKind::Unknown};
    std::string identifier;
    std::filesystem::path sysfs_path;
    std::string vendor;
    // Discovery is not execution-provider validation. This remains false
    // until a backend reports the target as selected and exercised.
    bool execution_verified{false};
};

// Linux sysfs inventory only. It does not load drivers, create contexts, or
// infer accelerator capabilities from a device name.
class LinuxAcceleratorInventory final {
public:
    static std::vector<AcceleratorInfo> discover(const std::filesystem::path& sysfs_root = "/sys");
};

} // namespace arise::hardware
