#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

namespace arise::arbiter {

enum class CgroupErrorCode {
    CgroupUnavailable,
    CgroupPermissionDenied,
    ControllerUnavailable,
    InvalidLimit,
    InvalidWorkloadId,
    ProcessAttachFailed,
    AlreadyExists,
    CleanupFailed,
    VerificationFailed,
    IoFailure,
};

struct CgroupError { CgroupErrorCode code; std::string message; };

template <typename T>
class CgroupResult final {
public:
    CgroupResult(T value) : data_(std::move(value)) {}
    CgroupResult(CgroupError error) : data_(std::move(error)) {}
    [[nodiscard]] explicit operator bool() const noexcept { return std::holds_alternative<T>(data_); }
    [[nodiscard]] const T& value() const& { return std::get<T>(data_); }
    [[nodiscard]] T&& value() && { return std::move(std::get<T>(data_)); }
    [[nodiscard]] const CgroupError& error() const { return std::get<CgroupError>(data_); }
private:
    std::variant<T, CgroupError> data_;
};

template <>
class CgroupResult<void> final {
public:
    CgroupResult() = default;
    CgroupResult(CgroupError error) : error_(std::move(error)) {}
    [[nodiscard]] explicit operator bool() const noexcept { return !error_.has_value(); }
    [[nodiscard]] const CgroupError& error() const { return *error_; }
private:
    std::optional<CgroupError> error_;
};

struct CgroupCpuMax {
    std::optional<std::uint64_t> quota_us; // nullopt means cgroup-v2's "max".
    std::uint64_t period_us{100000};
};

struct CgroupCpuStat {
    std::uint64_t usage_usec{0};
    std::uint64_t user_usec{0};
    std::uint64_t system_usec{0};
    std::uint64_t nr_periods{0};
    std::uint64_t nr_throttled{0};
    std::uint64_t throttled_usec{0};
};

struct CgroupInfo {
    bool v2_detected{false};
    bool usable{false};
    std::filesystem::path mount_path;
    std::filesystem::path delegated_root;
    std::set<std::string> available_controllers;
    std::set<std::string> enabled_controllers;
    std::string unavailable_reason;
};

struct CgroupManagerOptions {
    // A real existing cgroup-v2 directory below this process's delegated
    // boundary. Empty derives that boundary from /proc/self/cgroup.
    std::optional<std::filesystem::path> root_path;
    // systemd's DelegateSubgroup= value; ARISE manages the parent unit cgroup.
    std::string delegated_subgroup{"main"};
    std::string workload_subtree{"arise-workloads"};
};

class CGroupManager final {
public:
    explicit CGroupManager(CgroupManagerOptions options = {});
    ~CGroupManager();
    CGroupManager(const CGroupManager&) = delete;
    CGroupManager& operator=(const CGroupManager&) = delete;

    [[nodiscard]] CgroupInfo info() const;
    [[nodiscard]] CgroupResult<void> create_workload_cgroup(std::string_view workload_id);
    [[nodiscard]] CgroupResult<void> remove_workload_cgroup(std::string_view workload_id);
    [[nodiscard]] CgroupResult<void> set_cpu_limit(std::string_view workload_id, CgroupCpuMax limit);
    [[nodiscard]] CgroupResult<void> set_cpu_weight(std::string_view workload_id, std::uint32_t weight);
    [[nodiscard]] CgroupResult<void> set_memory_limit(std::string_view workload_id, std::optional<std::uint64_t> max_bytes);
    [[nodiscard]] CgroupResult<void> attach_process(std::string_view workload_id, int pid);
    [[nodiscard]] CgroupResult<void> detach_process(int pid);
    [[nodiscard]] CgroupResult<CgroupCpuMax> read_cpu_limit(std::string_view workload_id) const;
    [[nodiscard]] CgroupResult<CgroupCpuStat> read_cpu_stat(std::string_view workload_id) const;
    [[nodiscard]] CgroupResult<std::uint32_t> read_cpu_weight(std::string_view workload_id) const;
    [[nodiscard]] CgroupResult<std::optional<std::uint64_t>> read_memory_limit(std::string_view workload_id) const;
    [[nodiscard]] CgroupResult<std::filesystem::path> workload_path(std::string_view workload_id) const;

private:
    [[nodiscard]] CgroupResult<void> initialize_locked();
    [[nodiscard]] CgroupResult<void> ensure_workload_subtree_locked();
    [[nodiscard]] CgroupResult<void> leave_delegated_root_locked();
    std::filesystem::path origin_;
    [[nodiscard]] CgroupResult<void> ensure_controller_locked(std::string_view controller);
    [[nodiscard]] CgroupResult<void> validate_workload_id(std::string_view workload_id) const;
    [[nodiscard]] CgroupResult<void> require_usable_locked() const;
    [[nodiscard]] CgroupResult<void> write_workload_file_locked(std::string_view workload_id, std::string_view file, std::string_view value);
    [[nodiscard]] CgroupResult<std::string> read_workload_file_locked(std::string_view workload_id, std::string_view file) const;
    [[nodiscard]] CgroupResult<std::filesystem::path> workload_path_locked(std::string_view workload_id) const;

    CgroupManagerOptions options_;
    mutable std::mutex mutex_;
    CgroupInfo info_;
    std::filesystem::path workload_root_;
    bool workload_root_owned_{false};
    std::set<std::string> owned_workloads_;
};

} // namespace arise::arbiter
