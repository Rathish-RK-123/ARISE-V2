#include <gtest/gtest.h>

#include "arise/arbiter/cgroup_manager.hpp"
#include "arise/arbiter/resource_arbiter.hpp"

#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <sys/wait.h>
#include <unistd.h>

using namespace arise::arbiter;

namespace {
std::optional<std::filesystem::path> privileged_test_root() {
    const char* root = std::getenv("ARISE_CGROUP_TEST_ROOT");
    if (root == nullptr || *root == '\0') return std::nullopt;
    return std::filesystem::path(root);
}

CgroupManagerOptions delegated_options() {
    const auto root = privileged_test_root();
    return root ? CgroupManagerOptions{.root_path = *root} : CgroupManagerOptions{};
}

std::string process_cgroup(const pid_t pid) {
    std::ifstream input("/proc/" + std::to_string(pid) + "/cgroup");
    std::string line;
    while (std::getline(input, line)) if (line.starts_with("0::")) return line.substr(3);
    return {};
}

pid_t busy_worker() {
    const pid_t child = ::fork();
    if (child == 0) {
        volatile std::uint64_t accumulator = 1;
        for (;;) accumulator = accumulator * 1664525U + 1013904223U;
    }
    return child;
}

struct WorkerGuard {
    pid_t pid{-1};
    ~WorkerGuard() {
        if (pid > 0) {
            (void)::kill(pid, SIGTERM);
            (void)::waitpid(pid, nullptr, 0);
        }
    }
    void stop() {
        ASSERT_GT(pid, 0);
        ASSERT_EQ(::kill(pid, SIGTERM), 0);
        ASSERT_EQ(::waitpid(pid, nullptr, 0), pid);
        pid = -1;
    }
};
} // namespace

// Regression: quotas were fixed fractions of ONE core, so a 4-core daemon was
// capped at one core even when NOMINAL. They now scale with the tenant's full quota.
TEST(ResourceArbiterPolicyTest, QuotaScalesWithTheTenantsFullQuota) {
    for (const int cores : {1, 4, 8}) {
        WorkloadTenant tenant;
        tenant.id = "w";
        tenant.priority = 5;
        tenant.full_cpu_quota_us = cores * 100000;
        tenant.assigned_cpu_quota_us = tenant.full_cpu_quota_us;
        const auto nominal = ResourceArbiter::policy_preview(tenant, ThermalState::Nominal);
        EXPECT_EQ(nominal.assigned_cpu_quota_us, cores * 100000) << "NOMINAL must not cap below the machine";
        EXPECT_FALSE(nominal.throttled);
        const auto hot = ResourceArbiter::policy_preview(tenant, ThermalState::Hot);
        EXPECT_EQ(hot.assigned_cpu_quota_us, cores * 75000);
        EXPECT_TRUE(hot.throttled);
        const auto emergency = ResourceArbiter::policy_preview(tenant, ThermalState::Emergency);
        EXPECT_EQ(emergency.assigned_cpu_quota_us, cores * 40000);
    }
}

TEST(ResourceArbiterPolicyTest, LowPriorityIsThrottledFirstAndCriticalLast) {
    WorkloadTenant low;
    low.priority = 2;
    WorkloadTenant top;
    top.priority = 10;
    EXPECT_LT(ResourceArbiter::policy_preview(low, ThermalState::Hot).assigned_cpu_quota_us,
              ResourceArbiter::policy_preview(top, ThermalState::Hot).assigned_cpu_quota_us);
    EXPECT_EQ(ResourceArbiter::policy_preview(top, ThermalState::Hot).assigned_cpu_quota_us, top.full_cpu_quota_us);
}

TEST(CGroupManagerTest, DetectsActualCgroupV2Hierarchy) {
    CGroupManager manager;
    const auto info = manager.info();
    if (!info.v2_detected) GTEST_SKIP() << "this host has no cgroup-v2 unified hierarchy: " << info.unavailable_reason;
    EXPECT_FALSE(info.mount_path.empty());
    EXPECT_TRUE(std::filesystem::exists(info.mount_path / "cgroup.controllers"));
    EXPECT_TRUE(std::filesystem::exists(info.delegated_root / "cgroup.subtree_control"));
}

TEST(CGroupManagerTest, NeverTreatsTmpAsACgroupRoot) {
    const auto path = std::filesystem::temp_directory_path() /
                      ("arise-cgroup-must-not-be-created-" + std::to_string(::getpid()));
    ASSERT_FALSE(std::filesystem::exists(path));
    CGroupManager manager({.root_path = path});
    EXPECT_FALSE(manager.info().usable);
    EXPECT_FALSE(std::filesystem::exists(path));
}

TEST(CGroupManagerTest, RejectsTraversalAndInvalidLimitsBeforeKernelMutation) {
    CGroupManager manager;
    const auto traversal = manager.create_workload_cgroup("../outside");
    ASSERT_FALSE(traversal);
    EXPECT_EQ(traversal.error().code, CgroupErrorCode::InvalidWorkloadId);
    const auto invalid_weight = manager.set_cpu_weight("valid-id", 0);
    ASSERT_FALSE(invalid_weight);
    EXPECT_EQ(invalid_weight.error().code, CgroupErrorCode::InvalidLimit);
    const auto invalid_quota = manager.set_cpu_limit("valid-id", {.quota_us = 0, .period_us = 100000});
    ASSERT_FALSE(invalid_quota);
    EXPECT_EQ(invalid_quota.error().code, CgroupErrorCode::InvalidLimit);
}

TEST(CGroupManagerTest, ReportsUndelegatedKernelPermissionInsteadOfFallback) {
    CGroupManager manager;
    if (!manager.info().usable) GTEST_SKIP() << "cgroup-v2 unavailable: " << manager.info().unavailable_reason;
    const auto result = manager.create_workload_cgroup("undelegated-attempt");
    if (result) {
        ASSERT_TRUE(manager.remove_workload_cgroup("undelegated-attempt"));
        GTEST_SKIP() << "this test runs in a delegated/root cgroup; permission denial is not expected";
    }
    EXPECT_EQ(result.error().code, CgroupErrorCode::CgroupPermissionDenied)
        << result.error().message;
}

TEST(CGroupManagerIntegrationTest, CreatesKernelCgroupsWritesAndReadsBackLimitsAndAttachesProcess) {
    CGroupManager manager(delegated_options());
    if (!manager.info().usable) GTEST_SKIP() << "configured cgroup test root is unavailable: " << manager.info().unavailable_reason;
    const auto info = manager.info();
    if (!info.available_controllers.contains("cpu") || !info.available_controllers.contains("memory")) {
        GTEST_SKIP() << "delegated test root lacks required cpu and memory controllers";
    }
    ASSERT_TRUE(manager.create_workload_cgroup("real-workload-a"));
    ASSERT_TRUE(manager.set_cpu_limit("real-workload-a", {.quota_us = 50000, .period_us = 100000}));
    ASSERT_TRUE(manager.set_cpu_weight("real-workload-a", 500));
    ASSERT_TRUE(manager.set_memory_limit("real-workload-a", 64ULL * 1024ULL * 1024ULL));
    const auto cpu = manager.read_cpu_limit("real-workload-a");
    ASSERT_TRUE(cpu); ASSERT_TRUE(cpu.value().quota_us); EXPECT_EQ(*cpu.value().quota_us, 50000U); EXPECT_EQ(cpu.value().period_us, 100000U);
    const auto weight = manager.read_cpu_weight("real-workload-a"); ASSERT_TRUE(weight); EXPECT_EQ(weight.value(), 500U);
    const auto memory = manager.read_memory_limit("real-workload-a"); ASSERT_TRUE(memory); ASSERT_TRUE(memory.value()); EXPECT_EQ(*memory.value(), 64ULL * 1024ULL * 1024ULL);

    const pid_t child = ::fork();
    ASSERT_NE(child, -1);
    if (child == 0) { for (;;) ::pause(); }
    ASSERT_TRUE(manager.attach_process("real-workload-a", child));
    const auto path = manager.workload_path("real-workload-a");
    ASSERT_TRUE(path);
    const auto expected = "/" + std::filesystem::relative(path.value(), info.mount_path).string();
    EXPECT_EQ(process_cgroup(child), expected);
    ASSERT_EQ(::kill(child, SIGTERM), 0);
    ASSERT_EQ(::waitpid(child, nullptr, 0), child);
    ASSERT_TRUE(manager.remove_workload_cgroup("real-workload-a"));
}

TEST(CGroupManagerIntegrationTest, SerializesConcurrentRealCgroupOperations) {
    CGroupManager manager(delegated_options());
    if (!manager.info().usable || !manager.info().available_controllers.contains("cpu")) {
        GTEST_SKIP() << "delegated test root lacks usable cpu controller";
    }
    std::vector<std::future<CgroupResult<void>>> operations;
    for (unsigned int index = 0; index < 4; ++index) {
        operations.emplace_back(std::async(std::launch::async, [&manager, index] {
            const auto id = "parallel-" + std::to_string(index);
            const auto created = manager.create_workload_cgroup(id);
            if (!created) return created;
            const auto quota = manager.set_cpu_limit(id, {.quota_us = 50000 + index * 1000, .period_us = 100000});
            if (!quota) return quota;
            return manager.set_cpu_weight(id, 100 + index);
        }));
    }
    for (auto& operation : operations) ASSERT_TRUE(operation.get());
    for (unsigned int index = 0; index < 4; ++index) ASSERT_TRUE(manager.remove_workload_cgroup("parallel-" + std::to_string(index)));
}

TEST(ResourceArbiterIntegrationTest, RebalanceChangesKernelVisibleAllocationsForTwoWorkloads) {
    const auto root = privileged_test_root();
    auto manager = root ? std::make_unique<CGroupManager>(CgroupManagerOptions{.root_path = *root})
                        : std::make_unique<CGroupManager>();
    CGroupManager* const kernel = manager.get();
    if (!kernel->info().usable || !kernel->info().available_controllers.contains("cpu")) {
        GTEST_SKIP() << "delegated test root lacks usable cpu controller";
    }
    ResourceArbiter arbiter(std::move(manager));
    WorkloadTenant tenant_a;
    tenant_a.id = "workload-a"; tenant_a.type = "generic"; tenant_a.priority = 10;
    ASSERT_TRUE(arbiter.register_tenant(tenant_a));
    WorkloadTenant tenant_b;
    tenant_b.id = "workload-b"; tenant_b.type = "generic"; tenant_b.priority = 4;
    ASSERT_TRUE(arbiter.register_tenant(tenant_b));
    WorkerGuard worker_a{busy_worker()};
    WorkerGuard worker_b{busy_worker()};
    ASSERT_NE(worker_a.pid, -1); ASSERT_NE(worker_b.pid, -1);
    ASSERT_TRUE(arbiter.attach_process("workload-a", worker_a.pid));
    ASSERT_TRUE(arbiter.attach_process("workload-b", worker_b.pid));
    ASSERT_TRUE(arbiter.arbitrate(55.0, 3.0));
    const auto nominal_a = arbiter.kernel_allocation("workload-a");
    const auto nominal_b = arbiter.kernel_allocation("workload-b");
    ASSERT_TRUE(nominal_a); ASSERT_TRUE(nominal_b);
    ASSERT_TRUE(nominal_a.value().cpu_max.quota_us); ASSERT_TRUE(nominal_b.value().cpu_max.quota_us);
    EXPECT_EQ(*nominal_a.value().cpu_max.quota_us, 100000U);
    EXPECT_EQ(*nominal_b.value().cpu_max.quota_us, 100000U);
    const auto before = kernel->read_cpu_stat("workload-b"); ASSERT_TRUE(before);
    ASSERT_TRUE(arbiter.arbitrate(77.0, 5.5));
    const auto hot_a = arbiter.kernel_allocation("workload-a");
    const auto hot_b = arbiter.kernel_allocation("workload-b");
    ASSERT_TRUE(hot_a); ASSERT_TRUE(hot_b);
    ASSERT_TRUE(hot_a.value().cpu_max.quota_us); ASSERT_TRUE(hot_b.value().cpu_max.quota_us);
    EXPECT_EQ(*hot_a.value().cpu_max.quota_us, 100000U);
    EXPECT_EQ(*hot_b.value().cpu_max.quota_us, 50000U);
    EXPECT_NE(hot_a.value().cgroup_path, hot_b.value().cgroup_path);
    EXPECT_EQ(kernel->read_cpu_limit("workload-b").value().quota_us, hot_b.value().cpu_max.quota_us);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const auto after = kernel->read_cpu_stat("workload-b"); ASSERT_TRUE(after);
    EXPECT_GT(after.value().usage_usec, before.value().usage_usec);
    // A CPU-bound process with a 50% cpu.max quota must produce an observable
    // kernel throttling event. This deliberately proves throttling occurred,
    // without asserting a scheduler-dependent throughput ratio.
    EXPECT_GT(after.value().nr_throttled, before.value().nr_throttled);
    EXPECT_GT(after.value().throttled_usec, before.value().throttled_usec);
    std::cout << "cpu.stat workload-b: usage_usec=" << after.value().usage_usec
              << " nr_throttled=" << after.value().nr_throttled
              << " throttled_usec=" << after.value().throttled_usec << '\n';
    worker_a.stop();
    worker_b.stop();
    ASSERT_TRUE(arbiter.unregister_tenant("workload-a"));
    ASSERT_TRUE(arbiter.unregister_tenant("workload-b"));
}
