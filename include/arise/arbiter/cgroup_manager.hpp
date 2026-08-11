#pragma once

#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <unordered_map>

namespace arise {
namespace arbiter {

class CGroupManager {
public:
    explicit CGroupManager(std::string root_path = "/sys/fs/cgroup/arise")
        : root_path_(std::move(root_path)) {
        try {
            if (!std::filesystem::exists(root_path_)) {
                std::error_code ec;
                std::filesystem::create_directories(root_path_, ec);
                if (ec) {
                    root_path_ = "/tmp/cgroup_mock/arise";
                    std::filesystem::create_directories(root_path_, ec);
                }
            }
        } catch (...) {
            root_path_ = "/tmp/cgroup_mock/arise";
            std::error_code ec;
            std::filesystem::create_directories(root_path_, ec);
        }
    }

    bool create_workload_cgroup(const std::string& workload_id) {
        auto path = std::filesystem::path(root_path_) / workload_id;
        std::error_code ec;
        std::filesystem::create_directories(path, ec);
        return !ec;
    }

    bool set_cpu_limit(const std::string& workload_id, int quota_us, int period_us = 100000) {
        auto path = std::filesystem::path(root_path_) / workload_id / "cpu.max";
        std::ofstream ofs(path);
        if (!ofs.is_open()) return false;
        if (quota_us <= 0) {
            ofs << "max " << period_us;
        } else {
            ofs << quota_us << " " << period_us;
        }
        return ofs.good();
    }

    bool set_cpu_weight(const std::string& workload_id, int weight) {
        auto path = std::filesystem::path(root_path_) / workload_id / "cpu.weight";
        std::ofstream ofs(path);
        if (!ofs.is_open()) return false;
        ofs << weight;
        return ofs.good();
    }

    std::string get_root_path() const { return root_path_; }

private:
    std::string root_path_;
};

} // namespace arbiter
} // namespace arise
