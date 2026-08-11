#include <gtest/gtest.h>
#include "arise/arbiter/cgroup_manager.hpp"
#include "arise/arbiter/resource_arbiter.hpp"

using namespace arise::arbiter;

TEST(CGroupManagerTest, CreatesAndSetsCGroupLimits) {
    CGroupManager mgr("/tmp/cgroup_test_mock");
    EXPECT_TRUE(mgr.create_workload_cgroup("tenant_cv"));
    EXPECT_TRUE(mgr.set_cpu_limit("tenant_cv", 50000, 100000));
    EXPECT_TRUE(mgr.set_cpu_weight("tenant_cv", 500));
}

TEST(ResourceArbiterTest, MultiWorkloadArbitrationAndPriorityThrottling) {
    auto cgroup_mgr = std::make_unique<CGroupManager>("/tmp/cgroup_test_mock");
    ResourceArbiter arbiter(std::move(cgroup_mgr));

    // Register CV (Priority 10) and ASR (Priority 4) workloads running simultaneously
    WorkloadTenant cv_tenant{"tenant_cv", "ComputerVision", 10, 100000, 30, false};
    WorkloadTenant asr_tenant{"tenant_asr", "SpeechRecognition", 4, 100000, 10, false};

    arbiter.register_tenant(cv_tenant);
    arbiter.register_tenant(asr_tenant);
    EXPECT_EQ(arbiter.tenant_count(), 2);

    // 1. Nominal state (<70C): Both tenants receive 100% quota (100,000 us)
    arbiter.arbitrate(55.0, 3.0);
    EXPECT_EQ(arbiter.get_tenant("tenant_cv").assigned_cpu_quota_us, 100000);
    EXPECT_FALSE(arbiter.get_tenant("tenant_cv").throttled);
    EXPECT_EQ(arbiter.get_tenant("tenant_asr").assigned_cpu_quota_us, 100000);
    EXPECT_FALSE(arbiter.get_tenant("tenant_asr").throttled);

    // 2. Warm state (72C): Low priority ASR (P4) is throttled by 25% (75,000 us), CV (P10) remains untouched (100,000 us)
    arbiter.arbitrate(72.0, 4.5);
    EXPECT_EQ(arbiter.get_tenant("tenant_cv").assigned_cpu_quota_us, 100000);
    EXPECT_FALSE(arbiter.get_tenant("tenant_cv").throttled);
    EXPECT_EQ(arbiter.get_tenant("tenant_asr").assigned_cpu_quota_us, 75000);
    EXPECT_TRUE(arbiter.get_tenant("tenant_asr").throttled);

    // 3. Hot state (77C): Low priority ASR (P4) is throttled by 50% (50,000 us), CV (P10) remains unthrottled
    arbiter.arbitrate(77.0, 5.5);
    EXPECT_EQ(arbiter.get_tenant("tenant_cv").assigned_cpu_quota_us, 100000);
    EXPECT_FALSE(arbiter.get_tenant("tenant_cv").throttled);
    EXPECT_EQ(arbiter.get_tenant("tenant_asr").assigned_cpu_quota_us, 50000);
    EXPECT_TRUE(arbiter.get_tenant("tenant_asr").throttled);

    // 4. Emergency state (82C): Both are throttled per priority tiers (CV: 60,000 us, ASR: 20,000 us)
    arbiter.arbitrate(82.0, 6.5);
    EXPECT_EQ(arbiter.get_tenant("tenant_cv").assigned_cpu_quota_us, 60000);
    EXPECT_TRUE(arbiter.get_tenant("tenant_cv").throttled);
    EXPECT_EQ(arbiter.get_tenant("tenant_asr").assigned_cpu_quota_us, 20000);
    EXPECT_TRUE(arbiter.get_tenant("tenant_asr").throttled);
}
