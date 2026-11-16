#include "arise/arbiter/cgroup_manager.hpp"
#include "arise/arbiter/resource_arbiter.hpp"
#include <atomic>
#include <chrono>
#include <csignal>
#include <iostream>
#include <memory>
#include <thread>

namespace {
    std::atomic<bool> g_shutdown_requested{false};
}

extern "C" void signal_handler(int) {
    g_shutdown_requested.store(true, std::memory_order_relaxed);
}

int main(int argc, char** argv) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    std::cout << "==================================================" << std::endl;
    std::cout << "    ARISE MULTI-TENANT RESOURCE ARBITER DAEMON    " << std::endl;
    std::cout << "==================================================" << std::endl;

    auto cgroup_mgr = std::make_unique<arise::arbiter::CGroupManager>();
    const auto cgroup_info = cgroup_mgr->info();
    std::cout << "[ArbiterDaemon] cgroup-v2 root: " << cgroup_info.delegated_root << std::endl;
    if (!cgroup_info.usable) {
        std::cerr << "[ArbiterDaemon] cgroup enforcement unavailable: "
                  << cgroup_info.unavailable_reason << std::endl;
        return 2;
    }

    arise::arbiter::ResourceArbiter arbiter(std::move(cgroup_mgr));

    // Register 2 initial tenant workloads (ComputerVision + ASR)
    if (const auto cv = arbiter.register_tenant({.id = "workload_a", .type = "generic", .priority = 10,
                                                 .assigned_cpu_quota_us = 100000, .current_fps_limit = 30}); !cv) {
        std::cerr << "[ArbiterDaemon] failed to register workload_a: " << cv.error().message << std::endl;
        return 2;
    }
    if (const auto asr = arbiter.register_tenant({.id = "workload_b", .type = "generic", .priority = 4,
                                                  .assigned_cpu_quota_us = 100000, .current_fps_limit = 10}); !asr) {
        std::cerr << "[ArbiterDaemon] failed to register workload_b: " << asr.error().message << std::endl;
        return 2;
    }

    std::cout << "[ArbiterDaemon] Registered 2 active workload tenants: cv_workload_1 (Priority 10), asr_workload_1 (Priority 4)" << std::endl;

    if (argc > 1 && std::string(argv[1]) == "--daemon") {
        while (!g_shutdown_requested.load(std::memory_order_relaxed)) {
            if (const auto result = arbiter.arbitrate(55.0, 3.2); !result) {
                std::cerr << "[ArbiterDaemon] arbitration failed: " << result.error().message << std::endl;
                return 2;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    } else {
        // Run single arbitration pass and print status
        if (const auto result = arbiter.arbitrate(76.0, 5.4); !result) {
            std::cerr << "[ArbiterDaemon] arbitration failed: " << result.error().message << std::endl;
            return 2;
        }
        auto cv_tenant = *arbiter.tenant("workload_a");
        auto asr_tenant = *arbiter.tenant("workload_b");

        std::cout << "[ArbiterDaemon] Thermal Evaluation (Temp: 76C - HOT):" << std::endl;
        std::cout << "  - Tenant workload_a (P10): Quota = " << cv_tenant.assigned_cpu_quota_us << " us, Throttled = " << (cv_tenant.throttled ? "YES" : "NO") << std::endl;
        std::cout << "  - Tenant workload_b (P4) : Quota = " << asr_tenant.assigned_cpu_quota_us << " us, Throttled = " << (asr_tenant.throttled ? "YES" : "NO") << std::endl;
    }

    std::cout << "[ArbiterDaemon] Clean shutdown complete." << std::endl;
    return 0;
}
