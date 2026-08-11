#pragma once

#include "arise/arbiter/cgroup_manager.hpp"
#include <algorithm>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace arise {
namespace arbiter {

struct WorkloadTenant {
    std::string id;
    std::string type;
    int priority{5}; // 1 (lowest) to 10 (highest)
    int assigned_cpu_quota_us{100000}; // Default 100% of 1 core
    int current_fps_limit{30};
    bool throttled{false};
};

enum class ThermalState {
    Nominal,   // < 70C
    Warm,      // 70-74C
    Hot,       // 75-79C
    Emergency, // 80-84C
    Shutdown   // >= 85C
};

class ResourceArbiter {
public:
    explicit ResourceArbiter(std::unique_ptr<CGroupManager> cgroup_mgr = std::make_unique<CGroupManager>())
        : cgroup_mgr_(std::move(cgroup_mgr)) {}

    void register_tenant(const WorkloadTenant& tenant) {
        tenants_[tenant.id] = tenant;
        cgroup_mgr_->create_workload_cgroup(tenant.id);
        cgroup_mgr_->set_cpu_limit(tenant.id, tenant.assigned_cpu_quota_us);
    }

    void unregister_tenant(const std::string& workload_id) {
        tenants_.erase(workload_id);
    }

    void arbitrate(double temp_c, double power_w) {
        ThermalState state = ThermalState::Nominal;
        if (temp_c >= 85.0) state = ThermalState::Shutdown;
        else if (temp_c >= 80.0) state = ThermalState::Emergency;
        else if (temp_c >= 75.0) state = ThermalState::Hot;
        else if (temp_c >= 70.0) state = ThermalState::Warm;

        // Sort tenant IDs by priority ascending (lowest priority throttled first)
        std::vector<std::string> sorted_tenants;
        for (const auto& [id, tenant] : tenants_) {
            sorted_tenants.push_back(id);
        }
        std::sort(sorted_tenants.begin(), sorted_tenants.end(), [this](const std::string& a, const std::string& b) {
            return tenants_[a].priority < tenants_[b].priority;
        });

        for (const auto& id : sorted_tenants) {
            auto& t = tenants_[id];
            switch (state) {
                case ThermalState::Nominal:
                    t.assigned_cpu_quota_us = 100000; // 100% quota
                    t.throttled = false;
                    break;
                case ThermalState::Warm:
                    // Throttle low priority workloads (< 5) by 25%
                    if (t.priority < 5) {
                        t.assigned_cpu_quota_us = 75000;
                        t.throttled = true;
                    } else {
                        t.assigned_cpu_quota_us = 100000;
                        t.throttled = false;
                    }
                    break;
                case ThermalState::Hot:
                    // Throttle low priority (<5) by 50%, medium (<10) by 25%
                    if (t.priority < 5) {
                        t.assigned_cpu_quota_us = 50000;
                        t.throttled = true;
                    } else if (t.priority < 10) {
                        t.assigned_cpu_quota_us = 75000;
                        t.throttled = true;
                    } else {
                        t.assigned_cpu_quota_us = 100000;
                        t.throttled = false;
                    }
                    break;
                case ThermalState::Emergency:
                case ThermalState::Shutdown:
                    // Throttle low priority to minimum 20%, medium to 40%, high to 60%
                    if (t.priority < 5) t.assigned_cpu_quota_us = 20000;
                    else if (t.priority < 10) t.assigned_cpu_quota_us = 40000;
                    else t.assigned_cpu_quota_us = 60000;
                    t.throttled = true;
                    break;
            }
            cgroup_mgr_->set_cpu_limit(t.id, t.assigned_cpu_quota_us);
        }
    }

    const WorkloadTenant& get_tenant(const std::string& id) const {
        return tenants_.at(id);
    }

    size_t tenant_count() const { return tenants_.size(); }

private:
    std::unique_ptr<CGroupManager> cgroup_mgr_;
    std::unordered_map<std::string, WorkloadTenant> tenants_;
};

} // namespace arbiter
} // namespace arise
