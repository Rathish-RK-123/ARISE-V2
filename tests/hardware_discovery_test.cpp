#include <algorithm>
#include "arise/hardware/accelerator_inventory.hpp"

#include <gtest/gtest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace fs = std::filesystem;

class HardwareDiscoveryTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_root_ = fs::temp_directory_path() / ("arise_hw_test_" + std::to_string(std::rand()));
        sysfs_mock_ = test_root_ / "sys";
        proc_mock_ = test_root_ / "proc";
        fs::create_directories(sysfs_mock_);
        fs::create_directories(proc_mock_);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(test_root_, ec);
    }

    fs::path test_root_;
    fs::path sysfs_mock_;
    fs::path proc_mock_;
};

TEST_F(HardwareDiscoveryTest, DiscoversRealHostHardwareWithoutCrashing) {
    auto inv = arise::hardware::HardwareDiscoveryManager::discover();
    EXPECT_FALSE(inv.cpu.architecture.empty());
    EXPECT_GT(inv.cpu.logical_cores, 0u);
    EXPECT_FALSE(inv.to_json().empty());
}

TEST_F(HardwareDiscoveryTest, GracefullyHandlesMissingOrEmptySysfsAndProc) {
    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_EQ(inv.thermal.num_thermal_zones, 0u);
    EXPECT_FALSE(inv.gpu.detected);
    EXPECT_FALSE(inv.npu.detected);
    EXPECT_EQ(inv.thermal.state, arise::hardware::CapabilityState::Unknown);
}

TEST_F(HardwareDiscoveryTest, DiscoversMockCpuAndSimdFlags) {
    fs::create_directories(proc_mock_);
    {
        std::ofstream f(proc_mock_ / "cpuinfo");
        f << "vendor_id\t: AuthenticAMD\n"
          << "model name\t: AMD EPYC Processor\n"
          << "flags\t\t: fpu vme de pse tsc msr pae mce cx8 apic sep mtrr pge mca cmov pat pse36 clflush mmx fxsr sse sse2 ht syscall nx mmxext fxsr_opt pdpe1gb rdtscp lm constant_tsc rep_good nopl tsc_reliable nonstop_tsc cpuid extd_apicid tsc_known_freq pni pclmulqdq ssse3 fma cx16 sse4_1 sse4_2 x2apic movbe popcnt tsc_deadline_timer aes xsave avx f16c rdrand hypervisor lahf_lm cmp_legacy svm cr8_legacy abm sse4a misalignsse 3dnowprefetch osvw topoext perfctr_core ssbd ibpb vmmcall fsgsbase bmi1 avx2 smep bmi2 erms invpcid rdseed adx smap clflushopt clwb sha_ni xsaveopt xsavec xgetbv1 xsaves clzero irperf xsaveerptr rdpru wbnoinvd arat npt lbrv svm_lock nrip_save tsc_scale vmcb_clean flushbyasid decodeassists pausefilter pfthreshold v_vmsave_vmload vgif umip pku ospke vaes vpclmulqdq rdpid fsrm\n";
    }

    fs::path cpu0_freq = sysfs_mock_ / "devices/system/cpu/cpu0/cpufreq";
    fs::create_directories(cpu0_freq);
    {
        std::ofstream f1(cpu0_freq / "scaling_cur_freq");
        f1 << "2400000\n";
        std::ofstream f2(cpu0_freq / "scaling_max_freq");
        f2 << "3600000\n";
        std::ofstream f3(cpu0_freq / "scaling_governor");
        f3 << "performance\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_EQ(inv.cpu.vendor, "AuthenticAMD");
    EXPECT_EQ(inv.cpu.model_name, "AMD EPYC Processor");
    EXPECT_DOUBLE_EQ(inv.cpu.cur_freq_mhz, 2400.0);
    EXPECT_DOUBLE_EQ(inv.cpu.max_freq_mhz, 3600.0);
    EXPECT_EQ(inv.cpu.governor, "performance");
    EXPECT_TRUE(inv.cpu.cpufreq_controllable);

    // Check SIMD flag extraction
    EXPECT_NE(std::find(inv.cpu.simd_features.begin(), inv.cpu.simd_features.end(), "avx2"), inv.cpu.simd_features.end());
    EXPECT_NE(std::find(inv.cpu.simd_features.begin(), inv.cpu.simd_features.end(), "fma"), inv.cpu.simd_features.end());
}

TEST_F(HardwareDiscoveryTest, DiscoversMockGpuFromSysfsDrm) {
    fs::path card0 = sysfs_mock_ / "class/drm/card0/device";
    fs::create_directories(card0);
    {
        std::ofstream f(card0 / "vendor");
        f << "0x10de\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_TRUE(inv.gpu.detected);
    EXPECT_EQ(inv.gpu.name, "card0");
    EXPECT_EQ(inv.gpu.vendor, "0x10de");
    EXPECT_EQ(inv.gpu.state, arise::hardware::CapabilityState::Detected);
}

TEST_F(HardwareDiscoveryTest, DiscoversMockNpuFromSysfsAccelAndPlatform) {
    fs::path accel0 = sysfs_mock_ / "class/accel/accel0/device";
    fs::create_directories(accel0);
    {
        std::ofstream f(accel0 / "vendor");
        f << "0x1ac1\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_TRUE(inv.npu.detected);
    EXPECT_EQ(inv.npu.name, "accel0");
    EXPECT_EQ(inv.npu.vendor, "0x1ac1");
}

TEST_F(HardwareDiscoveryTest, DiscoversMockMemoryAndCgroupLimit) {
    {
        std::ofstream f(proc_mock_ / "meminfo");
        f << "MemTotal:       16384000 kB\n"
          << "MemFree:         4000000 kB\n"
          << "MemAvailable:    8000000 kB\n"
          << "SwapTotal:       2000000 kB\n"
          << "SwapFree:        1000000 kB\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_EQ(inv.memory.total_ram_bytes, 16384000ULL * 1024ULL);
    EXPECT_EQ(inv.memory.available_ram_bytes, 8000000ULL * 1024ULL);
    EXPECT_EQ(inv.memory.total_swap_bytes, 2000000ULL * 1024ULL);
}

TEST_F(HardwareDiscoveryTest, DiscoversThermalZonesAndHwmon) {
    fs::path zone0 = sysfs_mock_ / "class/thermal/thermal_zone0";
    fs::create_directories(zone0);
    {
        std::ofstream f1(zone0 / "type");
        f1 << "cpu-thermal\n";
        std::ofstream f2(zone0 / "temp");
        f2 << "45000\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_EQ(inv.thermal.num_thermal_zones, 1u);
    EXPECT_EQ(inv.thermal.primary_zone_name, "cpu-thermal");
    EXPECT_DOUBLE_EQ(inv.thermal.current_temp_c, 45.0);
    EXPECT_EQ(inv.thermal.state, arise::hardware::CapabilityState::Available);
}

TEST_F(HardwareDiscoveryTest, DiscoversCgroupV2AndControlStatus) {
    fs::path cgroup_file = sysfs_mock_ / "fs/cgroup/cgroup.controllers";
    fs::create_directories(cgroup_file.parent_path());
    {
        std::ofstream f(cgroup_file);
        f << "cpu memory pids io\n";
    }

    auto inv = arise::hardware::HardwareDiscoveryManager::discover(sysfs_mock_, proc_mock_);
    EXPECT_TRUE(inv.kernel.cgroup_v2_mounted);
    EXPECT_TRUE(inv.kernel.cpu_controller_available);
    EXPECT_TRUE(inv.kernel.memory_controller_available);
    EXPECT_TRUE(inv.kernel.pids_controller_available);
}
