#include "arise/arbiter/cgroup_manager.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cctype>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace arise::arbiter {
namespace {
constexpr std::uint64_t kMinCpuPeriodUs = 1000;
constexpr std::uint64_t kMaxCpuPeriodUs = 1000000;

CgroupError failure(const CgroupErrorCode code, std::string message) {
    return {code, std::move(message)};
}

std::string trim(std::string value) {
    const auto non_space = [](const unsigned char character) { return !std::isspace(character); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), non_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), non_space).base(), value.end());
    return value;
}

std::set<std::string> split_words(const std::string& value) {
    std::istringstream stream(value);
    std::set<std::string> words;
    for (std::string word; stream >> word;) words.insert(std::move(word));
    return words;
}

constexpr const char* kSupervisorLeaf = "arise-supervisor";

bool within(const std::filesystem::path& child, const std::filesystem::path& parent) {
    auto child_it = child.begin();
    for (auto parent_it = parent.begin(); parent_it != parent.end(); ++parent_it, ++child_it) {
        if (child_it == child.end() || *child_it != *parent_it) return false;
    }
    return true;
}

std::optional<std::filesystem::path> find_cgroup2_mount() {
    std::ifstream input("/proc/self/mountinfo");
    for (std::string line; std::getline(input, line);) {
        const auto separator = line.find(" - cgroup2 ");
        if (separator == std::string::npos) continue;
        std::istringstream fields(line.substr(0, separator));
        std::array<std::string, 5> required{};
        bool complete = true;
        for (auto& field : required) complete = complete && static_cast<bool>(fields >> field);
        if (complete) return std::filesystem::path(required[4]);
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> own_cgroup_path() {
    std::ifstream input("/proc/self/cgroup");
    for (std::string line; std::getline(input, line);) {
        if (!line.starts_with("0::")) continue;
        const std::string relative = line.substr(3);
        if (relative.empty() || relative.front() != '/') return std::nullopt;
        return std::filesystem::path(relative).lexically_relative("/");
    }
    return std::nullopt;
}

CgroupError errno_failure(const std::string& operation, const CgroupErrorCode fallback) {
    const int saved = errno;
    const std::string message = operation + ": " + std::strerror(saved);
    if (saved == EACCES || saved == EPERM) return failure(CgroupErrorCode::CgroupPermissionDenied, message);
    if (saved == EROFS || saved == ENODEV || saved == ENOENT) return failure(CgroupErrorCode::CgroupUnavailable, message);
    return failure(fallback, message);
}

int open_directory(const std::filesystem::path& path) {
    return ::open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
}

CgroupResult<std::string> read_at(const int directory_fd, const std::string_view name) {
    const std::string filename{name};
    const int fd = ::openat(directory_fd, filename.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno_failure("open " + filename, CgroupErrorCode::IoFailure);
    std::array<char, 512> buffer{};
    std::string value;
    for (;;) {
        const auto size = ::read(fd, buffer.data(), buffer.size());
        if (size == 0) break;
        if (size < 0) {
            const auto result = errno_failure("read " + filename, CgroupErrorCode::IoFailure);
            ::close(fd);
            return result;
        }
        value.append(buffer.data(), static_cast<size_t>(size));
        if (value.size() > 8192) {
            ::close(fd);
            return failure(CgroupErrorCode::IoFailure, "read " + filename + ": unexpectedly large control value");
        }
    }
    ::close(fd);
    return trim(std::move(value));
}

CgroupResult<void> write_at(const int directory_fd, const std::string_view name,
                            const std::string_view value, const CgroupErrorCode fallback) {
    const std::string filename{name};
    const int fd = ::openat(directory_fd, filename.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return errno_failure("open " + filename, fallback);
    size_t written = 0;
    while (written < value.size()) {
        const auto size = ::write(fd, value.data() + written, value.size() - written);
        if (size < 0) {
            const auto result = errno_failure("write " + filename, fallback);
            ::close(fd);
            return result;
        }
        written += static_cast<size_t>(size);
    }
    ::close(fd);
    return {};
}

template <typename Number>
std::optional<Number> number(const std::string& text) {
    Number parsed{};
    const auto [end, result] = std::from_chars(text.data(), text.data() + text.size(), parsed);
    if (result != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return parsed;
}
} // namespace

CGroupManager::CGroupManager(CgroupManagerOptions options) : options_(std::move(options)) {
    std::lock_guard lock(mutex_);
    const auto result = initialize_locked();
    if (!result) info_.unavailable_reason = result.error().message;
}

CGroupManager::~CGroupManager() {
    std::lock_guard lock(mutex_);
    for (const auto& id : owned_workloads_) (void)::rmdir((workload_root_ / id).c_str());
    if (workload_root_owned_) (void)::rmdir(workload_root_.c_str());
}

CgroupInfo CGroupManager::info() const { std::lock_guard lock(mutex_); return info_; }

CgroupResult<void> CGroupManager::initialize_locked() {
    const auto mount = find_cgroup2_mount();
    if (!mount) return failure(CgroupErrorCode::CgroupUnavailable, "no cgroup v2 mount found in /proc/self/mountinfo");
    const int mount_fd = open_directory(*mount);
    if (mount_fd < 0) return errno_failure("open cgroup v2 mount " + mount->string(), CgroupErrorCode::CgroupUnavailable);
    const auto mount_controllers = read_at(mount_fd, "cgroup.controllers");
    ::close(mount_fd);
    if (!mount_controllers) return mount_controllers.error();

    std::error_code filesystem_error;
    const auto canonical_mount = std::filesystem::canonical(*mount, filesystem_error);
    if (filesystem_error) return failure(CgroupErrorCode::CgroupUnavailable, "canonicalize cgroup v2 mount: " + filesystem_error.message());
    const auto own_relative = own_cgroup_path();
    if (!own_relative) return failure(CgroupErrorCode::CgroupUnavailable, "no unified hierarchy path in /proc/self/cgroup");
    const auto own = std::filesystem::canonical(canonical_mount / *own_relative, filesystem_error);
    if (filesystem_error) return failure(CgroupErrorCode::CgroupUnavailable, "canonicalize own cgroup: " + filesystem_error.message());
    auto boundary = own;
    if (boundary.filename() == options_.delegated_subgroup || boundary.filename() == kSupervisorLeaf) boundary = boundary.parent_path();
    const auto requested = options_.root_path ? *options_.root_path : boundary;
    const auto root = std::filesystem::canonical(requested, filesystem_error);
    if (filesystem_error) return failure(CgroupErrorCode::CgroupUnavailable, "configured cgroup root is not an existing cgroup v2 directory: " + filesystem_error.message());
    if (!within(root, canonical_mount)) return failure(CgroupErrorCode::CgroupUnavailable, "configured cgroup root is outside the cgroup v2 mount");
    if (!within(root, boundary)) return failure(CgroupErrorCode::CgroupPermissionDenied, "configured cgroup root is outside this process's delegated boundary");

    const int root_fd = open_directory(root);
    if (root_fd < 0) return errno_failure("open delegated cgroup root", CgroupErrorCode::CgroupUnavailable);
    const auto controllers = read_at(root_fd, "cgroup.controllers");
    const auto enabled = read_at(root_fd, "cgroup.subtree_control");
    ::close(root_fd);
    if (!controllers) return controllers.error();
    if (!enabled) return enabled.error();
    origin_ = own;
    info_ = {true, true, canonical_mount, root, split_words(controllers.value()), split_words(enabled.value()), {}};
    return {};
}

CgroupResult<void> CGroupManager::require_usable_locked() const {
    if (info_.usable) return {};
    return failure(CgroupErrorCode::CgroupUnavailable, info_.unavailable_reason.empty() ? "cgroup v2 is unavailable" : info_.unavailable_reason);
}

CgroupResult<void> CGroupManager::validate_workload_id(const std::string_view id) const {
    if (id.empty() || id.size() > 64 || id == "." || id == "..") return failure(CgroupErrorCode::InvalidWorkloadId, "workload id must contain 1-64 safe characters");
    for (const char raw_character : id) {
        const auto character = static_cast<unsigned char>(raw_character);
        if (!(std::isalnum(character) || character == '-' || character == '_' || character == '.')) {
            return failure(CgroupErrorCode::InvalidWorkloadId, "workload id contains an unsafe path character");
        }
    }
    return {};
}

CgroupResult<void> CGroupManager::ensure_workload_subtree_locked() {
    if (const auto usable = require_usable_locked(); !usable) return usable.error();
    if (!workload_root_.empty()) return {};
    const std::string& name = options_.workload_subtree;
    if (name.empty() || name == "." || name == ".." || name.find('/') != std::string::npos) return failure(CgroupErrorCode::InvalidWorkloadId, "workload subtree is not a single cgroup name");
    const int root_fd = open_directory(info_.delegated_root);
    if (root_fd < 0) return errno_failure("open delegated cgroup root", CgroupErrorCode::CgroupUnavailable);
    if (::mkdirat(root_fd, name.c_str(), 0755) == 0) workload_root_owned_ = true;
    else if (errno != EEXIST) { const auto result = errno_failure("create ARISE workload subtree", CgroupErrorCode::IoFailure); ::close(root_fd); return result; }
    const int child_fd = ::openat(root_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    ::close(root_fd);
    if (child_fd < 0) return errno_failure("open ARISE workload subtree", CgroupErrorCode::IoFailure);
    ::close(child_fd);
    workload_root_ = info_.delegated_root / name;
    return {};
}

CgroupResult<void> CGroupManager::ensure_controller_locked(const std::string_view controller) {
    if (const auto usable = require_usable_locked(); !usable) return usable.error();
    const std::string name{controller};
    if (!info_.available_controllers.contains(name)) return failure(CgroupErrorCode::ControllerUnavailable, "controller '" + name + "' is unavailable in the delegated cgroup");
    // A v2 controller must be enabled by every intermediate parent before a
    // leaf can expose its control file. ARISE places leaf workloads below its
    // own `arise-workloads` cgroup, so enabling only the delegated root makes
    // cpu.max/memory.max absent from those leaves.
    const auto enable_at = [&](const std::filesystem::path& path, const std::string_view label) -> CgroupResult<std::set<std::string>> {
        const int fd = open_directory(path);
        if (fd < 0) return errno_failure("open " + std::string(label), CgroupErrorCode::CgroupUnavailable);
        const auto current = read_at(fd, "cgroup.subtree_control");
        if (!current) { ::close(fd); return current.error(); }
        auto enabled = split_words(current.value());
        if (!enabled.contains(name)) {
            const auto wrote = write_at(fd, "cgroup.subtree_control", "+" + name, CgroupErrorCode::ControllerUnavailable);
            if (!wrote) { ::close(fd); return wrote.error(); }
            const auto readback = read_at(fd, "cgroup.subtree_control");
            ::close(fd);
            if (!readback) return readback.error();
            enabled = split_words(readback.value());
            if (!enabled.contains(name)) {
                return failure(CgroupErrorCode::VerificationFailed,
                               "controller '" + name + "' was not enabled in " + std::string(label));
            }
        } else {
            ::close(fd);
        }
        return enabled;
    };

    // cgroup v2 forbids processes in a cgroup that delegates controllers to
    // children. Without systemd's DelegateSubgroup= (systemd < 254) this
    // process starts in the delegated root, so move it into a leaf first.
    if (origin_ == info_.delegated_root) {
        if (const auto moved = leave_delegated_root_locked(); !moved) return moved.error();
    }
    const auto root_enabled = enable_at(info_.delegated_root, "delegated cgroup root");
    if (!root_enabled) return root_enabled.error();
    info_.enabled_controllers = root_enabled.value();
    if (const auto subtree = ensure_workload_subtree_locked(); !subtree) return subtree.error();
    const auto subtree_enabled = enable_at(workload_root_, "ARISE workload subtree");
    if (!subtree_enabled) return subtree_enabled.error();
    return {};
}

CgroupResult<void> CGroupManager::leave_delegated_root_locked() {
    const auto leaf = info_.delegated_root / kSupervisorLeaf;
    if (::mkdir(leaf.c_str(), 0755) != 0 && errno != EEXIST) return errno_failure("create supervisor cgroup", CgroupErrorCode::IoFailure);
    const int fd = open_directory(leaf);
    if (fd < 0) return errno_failure("open supervisor cgroup", CgroupErrorCode::IoFailure);
    const auto moved = write_at(fd, "cgroup.procs", std::to_string(::getpid()), CgroupErrorCode::ProcessAttachFailed);
    ::close(fd);
    if (moved) origin_ = leaf;
    return moved;
}

CgroupResult<void> CGroupManager::create_workload_cgroup(const std::string_view id) {
    std::lock_guard lock(mutex_);
    if (const auto valid = validate_workload_id(id); !valid) return valid.error();
    if (const auto subtree = ensure_workload_subtree_locked(); !subtree) return subtree.error();
    const int root_fd = open_directory(workload_root_);
    if (root_fd < 0) return errno_failure("open ARISE workload subtree", CgroupErrorCode::IoFailure);
    const std::string name{id};
    if (::mkdirat(root_fd, name.c_str(), 0755) != 0) { const auto result = errno_failure("create workload cgroup '" + name + "'", CgroupErrorCode::AlreadyExists); ::close(root_fd); return result; }
    const int workload_fd = ::openat(root_fd, name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    ::close(root_fd);
    if (workload_fd < 0) return errno_failure("open created workload cgroup", CgroupErrorCode::VerificationFailed);
    ::close(workload_fd);
    owned_workloads_.insert(name);
    return {};
}

CgroupResult<std::filesystem::path> CGroupManager::workload_path_locked(const std::string_view id) const {
    if (const auto valid = validate_workload_id(id); !valid) return valid.error();
    if (const auto usable = require_usable_locked(); !usable) return usable.error();
    if (workload_root_.empty() || !owned_workloads_.contains(std::string(id))) return failure(CgroupErrorCode::CgroupUnavailable, "workload cgroup is not owned by this manager");
    return workload_root_ / std::string(id);
}

CgroupResult<std::filesystem::path> CGroupManager::workload_path(const std::string_view id) const { std::lock_guard lock(mutex_); return workload_path_locked(id); }

CgroupResult<void> CGroupManager::remove_workload_cgroup(const std::string_view id) {
    std::lock_guard lock(mutex_);
    const auto path = workload_path_locked(id);
    if (!path) return path.error();
    if (::rmdir(path.value().c_str()) != 0) return errno_failure("remove workload cgroup", CgroupErrorCode::CleanupFailed);
    owned_workloads_.erase(std::string(id));
    return {};
}

CgroupResult<void> CGroupManager::write_workload_file_locked(const std::string_view id, const std::string_view file, const std::string_view value) {
    const auto path = workload_path_locked(id);
    if (!path) return path.error();
    const int fd = open_directory(path.value());
    if (fd < 0) return errno_failure("open workload cgroup", CgroupErrorCode::IoFailure);
    const auto result = write_at(fd, file, value, CgroupErrorCode::IoFailure);
    ::close(fd);
    return result;
}

CgroupResult<std::string> CGroupManager::read_workload_file_locked(const std::string_view id, const std::string_view file) const {
    const auto path = workload_path_locked(id);
    if (!path) return path.error();
    const int fd = open_directory(path.value());
    if (fd < 0) return errno_failure("open workload cgroup", CgroupErrorCode::IoFailure);
    const auto result = read_at(fd, file);
    ::close(fd);
    return result;
}

CgroupResult<void> CGroupManager::set_cpu_limit(const std::string_view id, const CgroupCpuMax limit) {
    if (limit.period_us < kMinCpuPeriodUs || limit.period_us > kMaxCpuPeriodUs || (limit.quota_us && *limit.quota_us == 0)) return failure(CgroupErrorCode::InvalidLimit, "cpu.max period must be 1000..1000000 us and quota must be positive or max");
    std::lock_guard lock(mutex_);
    if (const auto controller = ensure_controller_locked("cpu"); !controller) return controller.error();
    const std::string expected = (limit.quota_us ? std::to_string(*limit.quota_us) : "max") + " " + std::to_string(limit.period_us);
    const auto wrote = write_workload_file_locked(id, "cpu.max", expected);
    if (!wrote) return wrote.error();
    const auto readback = read_workload_file_locked(id, "cpu.max");
    if (!readback) return readback.error();
    if (readback.value() != expected) return failure(CgroupErrorCode::VerificationFailed, "cpu.max readback differs from the requested kernel value");
    return {};
}

CgroupResult<void> CGroupManager::set_cpu_weight(const std::string_view id, const std::uint32_t weight) {
    if (weight < 1 || weight > 10000) return failure(CgroupErrorCode::InvalidLimit, "cpu.weight must be in 1..10000");
    std::lock_guard lock(mutex_);
    if (const auto controller = ensure_controller_locked("cpu"); !controller) return controller.error();
    const std::string expected = std::to_string(weight);
    const auto wrote = write_workload_file_locked(id, "cpu.weight", expected);
    if (!wrote) return wrote.error();
    const auto readback = read_workload_file_locked(id, "cpu.weight");
    if (!readback) return readback.error();
    if (readback.value() != expected) return failure(CgroupErrorCode::VerificationFailed, "cpu.weight readback differs from the requested kernel value");
    return {};
}

CgroupResult<void> CGroupManager::set_memory_limit(const std::string_view id, const std::optional<std::uint64_t> max_bytes) {
    std::lock_guard lock(mutex_);
    if (const auto controller = ensure_controller_locked("memory"); !controller) return controller.error();
    const std::string expected = max_bytes ? std::to_string(*max_bytes) : "max";
    const auto wrote = write_workload_file_locked(id, "memory.max", expected);
    if (!wrote) return wrote.error();
    const auto readback = read_workload_file_locked(id, "memory.max");
    if (!readback) return readback.error();
    if (readback.value() != expected) return failure(CgroupErrorCode::VerificationFailed, "memory.max readback differs from the requested kernel value");
    return {};
}

CgroupResult<void> CGroupManager::attach_process(const std::string_view id, const int pid) {
    if (pid <= 0) return failure(CgroupErrorCode::ProcessAttachFailed, "cgroup.procs requires a positive PID");
    std::lock_guard lock(mutex_);
    const auto result = write_workload_file_locked(id, "cgroup.procs", std::to_string(pid));
    if (!result) return result.error().code == CgroupErrorCode::CgroupPermissionDenied ? result.error() : failure(CgroupErrorCode::ProcessAttachFailed, result.error().message);
    return {};
}

CgroupResult<void> CGroupManager::detach_process(const int pid) {
    if (pid <= 0) return failure(CgroupErrorCode::ProcessAttachFailed, "cgroup.procs requires a positive PID");
    std::lock_guard lock(mutex_);
    if (const auto usable = require_usable_locked(); !usable) return usable.error();
    // Return the process to the leaf it came from. The delegated root has
    // controllers enabled and therefore rejects processes with EBUSY.
    const int fd = open_directory(origin_);
    if (fd < 0) return errno_failure("open origin cgroup", CgroupErrorCode::CgroupUnavailable);
    const auto result = write_at(fd, "cgroup.procs", std::to_string(pid), CgroupErrorCode::ProcessAttachFailed);
    ::close(fd);
    return result;
}

CgroupResult<CgroupCpuMax> CGroupManager::read_cpu_limit(const std::string_view id) const {
    std::lock_guard lock(mutex_);
    const auto text = read_workload_file_locked(id, "cpu.max");
    if (!text) return text.error();
    std::istringstream input(text.value()); std::string quota; std::string period;
    if (!(input >> quota >> period) || (input >> std::ws && !input.eof())) return failure(CgroupErrorCode::VerificationFailed, "malformed cpu.max readback");
    const auto parsed_period = number<std::uint64_t>(period);
    if (!parsed_period) return failure(CgroupErrorCode::VerificationFailed, "malformed cpu.max period readback");
    if (quota == "max") return CgroupCpuMax{std::nullopt, *parsed_period};
    const auto parsed_quota = number<std::uint64_t>(quota);
    if (!parsed_quota) return failure(CgroupErrorCode::VerificationFailed, "malformed cpu.max quota readback");
    return CgroupCpuMax{*parsed_quota, *parsed_period};
}

CgroupResult<CgroupCpuStat> CGroupManager::read_cpu_stat(const std::string_view id) const {
    std::lock_guard lock(mutex_);
    const auto text = read_workload_file_locked(id, "cpu.stat");
    if (!text) return text.error();
    CgroupCpuStat stat;
    std::istringstream input(text.value());
    std::string key;
    std::string value;
    while (input >> key >> value) {
        const auto parsed = number<std::uint64_t>(value);
        if (!parsed) return failure(CgroupErrorCode::VerificationFailed, "malformed cpu.stat value for " + key);
        if (key == "usage_usec") stat.usage_usec = *parsed;
        else if (key == "user_usec") stat.user_usec = *parsed;
        else if (key == "system_usec") stat.system_usec = *parsed;
        else if (key == "nr_periods") stat.nr_periods = *parsed;
        else if (key == "nr_throttled") stat.nr_throttled = *parsed;
        else if (key == "throttled_usec") stat.throttled_usec = *parsed;
    }
    return stat;
}

CgroupResult<std::uint32_t> CGroupManager::read_cpu_weight(const std::string_view id) const {
    std::lock_guard lock(mutex_);
    const auto text = read_workload_file_locked(id, "cpu.weight");
    if (!text) return text.error();
    const auto parsed = number<std::uint32_t>(text.value());
    if (!parsed) return failure(CgroupErrorCode::VerificationFailed, "malformed cpu.weight readback");
    return *parsed;
}

CgroupResult<std::optional<std::uint64_t>> CGroupManager::read_memory_limit(const std::string_view id) const {
    std::lock_guard lock(mutex_);
    const auto text = read_workload_file_locked(id, "memory.max");
    if (!text) return text.error();
    if (text.value() == "max") return std::optional<std::uint64_t>{};
    const auto parsed = number<std::uint64_t>(text.value());
    if (!parsed) return failure(CgroupErrorCode::VerificationFailed, "malformed memory.max readback");
    return std::optional<std::uint64_t>{*parsed};
}

} // namespace arise::arbiter
