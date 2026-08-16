#include "arise/hardware/accelerator_inventory.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <thread>

namespace arise::hardware {
namespace {

std::string read_first_line(const std::filesystem::path& path) {
    std::ifstream input(path);
    std::string value;
    std::getline(input, value);
    return value;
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
        if (lower.find("npu") == std::string::npos && lower.find("neural") == std::string::npos) continue;
        output->push_back({AcceleratorKind::Npu, identifier, entry.path(), read_first_line(entry.path() / "vendor"), false});
    }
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

} // namespace arise::hardware
