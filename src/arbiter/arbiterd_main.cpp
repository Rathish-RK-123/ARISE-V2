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
    std::cout << "[ArbiterDaemon] Initialized CGroupManager at: " << cgroup_mgr->get_root_path() << std::endl;

    arise::arbiter::ResourceArbiter arbiter(std::move(cgroup_mgr));

    // Register 2 initial tenant workloads (ComputerVision + ASR)
    arbiter.register_tenant({"cv_workload_1", "ComputerVision", 10, 100000, 30, false});
    arbiter.register_tenant({"asr_workload_1", "SpeechRecognition", 4, 100000, 10, false});

    std::cout << "[ArbiterDaemon] Registered 2 active workload tenants: cv_workload_1 (Priority 10), asr_workload_1 (Priority 4)" << std::endl;

    if (argc > 1 && std::string(argv[1]) == "--daemon") {
        while (!g_shutdown_requested.load(std::memory_order_relaxed)) {
            arbiter.arbitrate(55.0, 3.2); // Nominal thermal tick
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    } else {
        // Run single arbitration pass and print status
        arbiter.arbitrate(76.0, 5.4); // Hot thermal state
        auto cv_tenant = arbiter.get_tenant("cv_workload_1");
        auto asr_tenant = arbiter.get_tenant("asr_workload_1");

        std::cout << "[ArbiterDaemon] Thermal Evaluation (Temp: 76C - HOT):" << std::endl;
        std::cout << "  - Tenant cv_workload_1  (P10): Quota = " << cv_tenant.assigned_cpu_quota_us << " us, Throttled = " << (cv_tenant.throttled ? "YES" : "NO") << std::endl;
        std::cout << "  - Tenant asr_workload_1 (P4) : Quota = " << asr_tenant.assigned_cpu_quota_us << " us, Throttled = " << (asr_tenant.throttled ? "YES" : "NO") << std::endl;
    }

    std::cout << "[ArbiterDaemon] Clean shutdown complete." << std::endl;
    return 0;
}
