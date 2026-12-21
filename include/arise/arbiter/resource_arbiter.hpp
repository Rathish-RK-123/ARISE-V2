#pragma once

#include "arise/arbiter/cgroup_manager.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace arise::arbiter {

struct WorkloadTenant {
    std::string id;
    std::string type;
    int priority{5}; // 1 (lowest) to 10 (highest)
    int assigned_cpu_quota_us{100000};
    // Quota when unrestricted, per 100 ms period (100000 = one core).
    int full_cpu_quota_us{100000};
    int current_fps_limit{30};
    bool throttled{false};
    std::uint32_t cpu_weight{500};
    std::optional<std::uint64_t> memory_max_bytes;
    std::optional<int> pid;
};

struct KernelAllocation {
    CgroupCpuMax cpu_max;
    std::uint32_t cpu_weight{0};
    std::optional<std::uint64_t> memory_max_bytes;
    std::filesystem::path cgroup_path;
};

enum class ThermalState { Nominal, Warm, Hot, Emergency, Shutdown };

// ResourceArbiter is deliberately generic: IDs identify processes/workloads,
// while the kernel-visible allocation is delegated to CGroupManager.
class ResourceArbiter final {
public:
    explicit ResourceArbiter(std::unique_ptr<CGroupManager> cgroup_manager = std::make_unique<CGroupManager>())
        : cgroup_manager_(std::move(cgroup_manager)) {}

    [[nodiscard]] CgroupResult<void> register_tenant(WorkloadTenant tenant) {
        if (tenant.id.empty() || tenant.priority < 1 || tenant.priority > 10 || tenant.assigned_cpu_quota_us <= 0 ||
            tenant.full_cpu_quota_us <= 0) {
            return {{CgroupErrorCode::InvalidLimit, "tenant priority must be 1..10 and CPU quota must be positive"}};
        }
        std::lock_guard lock(mutex_);
        if (tenants_.contains(tenant.id)) return {{CgroupErrorCode::AlreadyExists, "tenant is already registered"}};
        tenant.cpu_weight = static_cast<std::uint32_t>(tenant.priority * 1000);
        if (const auto created = cgroup_manager_->create_workload_cgroup(tenant.id); !created) return created;
        const auto rollback = [&] { (void)cgroup_manager_->remove_workload_cgroup(tenant.id); };
        if (const auto quota = cgroup_manager_->set_cpu_limit(tenant.id, {static_cast<std::uint64_t>(tenant.assigned_cpu_quota_us), 100000}); !quota) { rollback(); return quota; }
        if (const auto weight = cgroup_manager_->set_cpu_weight(tenant.id, tenant.cpu_weight); !weight) { rollback(); return weight; }
        // KernelAllocation always reports memory.max. Initialize it even when
        // the policy has no finite cap so the manager enables the controller
        // through ARISE's hierarchy and verifies the real "max" readback.
        if (const auto memory = cgroup_manager_->set_memory_limit(tenant.id, tenant.memory_max_bytes); !memory) { rollback(); return memory; }
        if (tenant.pid) {
            if (const auto attached = cgroup_manager_->attach_process(tenant.id, *tenant.pid); !attached) { rollback(); return attached; }
        }
        tenants_.emplace(tenant.id, std::move(tenant));
        return {};
    }

    [[nodiscard]] CgroupResult<void> unregister_tenant(const std::string& workload_id) {
        std::lock_guard lock(mutex_);
        const auto tenant = tenants_.find(workload_id);
        if (tenant == tenants_.end()) return {{CgroupErrorCode::CgroupUnavailable, "tenant is not registered"}};
        if (const auto removed = cgroup_manager_->remove_workload_cgroup(workload_id); !removed) return removed;
        tenants_.erase(tenant);
        return {};
    }

    [[nodiscard]] CgroupResult<void> attach_process(const std::string& workload_id, const int pid) {
        std::lock_guard lock(mutex_);
        const auto tenant = tenants_.find(workload_id);
        if (tenant == tenants_.end()) return {{CgroupErrorCode::CgroupUnavailable, "tenant is not registered"}};
        const auto attached = cgroup_manager_->attach_process(workload_id, pid);
        if (attached) tenant->second.pid = pid;
        return attached;
    }

    [[nodiscard]] CgroupResult<void> detach_process(const std::string& workload_id, const int pid) {
        std::lock_guard lock(mutex_);
        const auto tenant = tenants_.find(workload_id);
        if (tenant == tenants_.end()) return {{CgroupErrorCode::CgroupUnavailable, "tenant is not registered"}};
        const auto detached = cgroup_manager_->detach_process(pid);
        if (detached && tenant->second.pid == pid) tenant->second.pid.reset();
        return detached;
    }

    [[nodiscard]] CgroupResult<void> update_memory_budget(const std::string& workload_id,
                                                           std::optional<std::uint64_t> max_bytes) {
        std::lock_guard lock(mutex_);
        const auto tenant = tenants_.find(workload_id);
        if (tenant == tenants_.end()) return {{CgroupErrorCode::CgroupUnavailable, "tenant is not registered"}};
        const auto applied = cgroup_manager_->set_memory_limit(workload_id, max_bytes);
        if (applied) tenant->second.memory_max_bytes = max_bytes;
        return applied;
    }

    [[nodiscard]] CgroupResult<void> arbitrate(const double temp_c, const double /*power_w*/) {
        std::lock_guard lock(mutex_);
        const auto state = thermal_state(temp_c);
        for (auto& [id, tenant] : tenants_) {
            apply_policy(tenant, state);
            if (const auto quota = cgroup_manager_->set_cpu_limit(id, {static_cast<std::uint64_t>(tenant.assigned_cpu_quota_us), 100000}); !quota) return quota;
            if (const auto weight = cgroup_manager_->set_cpu_weight(id, tenant.cpu_weight); !weight) return weight;
        }
        return {};
    }

    [[nodiscard]] std::optional<WorkloadTenant> tenant(const std::string& id) const {
        std::lock_guard lock(mutex_);
        const auto found = tenants_.find(id);
        return found == tenants_.end() ? std::nullopt : std::optional<WorkloadTenant>{found->second};
    }
    [[nodiscard]] size_t tenant_count() const { std::lock_guard lock(mutex_); return tenants_.size(); }
    [[nodiscard]] CgroupInfo cgroup_info() const { return cgroup_manager_->info(); }
    [[nodiscard]] CgroupResult<KernelAllocation> kernel_allocation(const std::string& workload_id) const {
        std::lock_guard lock(mutex_);
        if (!tenants_.contains(workload_id)) return {{CgroupErrorCode::CgroupUnavailable, "tenant is not registered"}};
        const auto cpu = cgroup_manager_->read_cpu_limit(workload_id);
        if (!cpu) return cpu.error();
        const auto weight = cgroup_manager_->read_cpu_weight(workload_id);
        if (!weight) return weight.error();
        const auto memory = cgroup_manager_->read_memory_limit(workload_id);
        if (!memory) return memory.error();
        const auto path = cgroup_manager_->workload_path(workload_id);
        if (!path) return path.error();
        return KernelAllocation{cpu.value(), weight.value(), memory.value(), path.value()};
    }

    // The quota the thermal policy would assign, without touching a kernel.
    [[nodiscard]] static WorkloadTenant policy_preview(WorkloadTenant tenant, const ThermalState state) {
        apply_policy(tenant, state);
        return tenant;
    }

private:
    static ThermalState thermal_state(const double temp_c) {
        if (temp_c >= 85.0) return ThermalState::Shutdown;
        if (temp_c >= 80.0) return ThermalState::Emergency;
        if (temp_c >= 75.0) return ThermalState::Hot;
        if (temp_c >= 70.0) return ThermalState::Warm;
        return ThermalState::Nominal;
    }
    static void apply_policy(WorkloadTenant& tenant, const ThermalState state) {
        // Percentages of the tenant's unrestricted quota.
        int percent = 100;
        switch (state) {
            case ThermalState::Nominal: break;
            case ThermalState::Warm: percent = tenant.priority < 5 ? 75 : 100; break;
            case ThermalState::Hot: percent = tenant.priority < 5 ? 50 : (tenant.priority < 10 ? 75 : 100); break;
            case ThermalState::Emergency:
            case ThermalState::Shutdown: percent = tenant.priority < 5 ? 20 : (tenant.priority < 10 ? 40 : 60); break;
        }
        tenant.assigned_cpu_quota_us = static_cast<int>(static_cast<std::int64_t>(tenant.full_cpu_quota_us) * percent / 100);
        tenant.throttled = percent < 100;
    }

    std::unique_ptr<CGroupManager> cgroup_manager_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, WorkloadTenant> tenants_;
};

} // namespace arise::arbiter
