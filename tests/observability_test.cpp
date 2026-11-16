#include "arise/observability.hpp"
#include "arise/hardware/accelerator_inventory.hpp"

#include <gtest/gtest.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace arise::observability;

TEST(ObservabilityTest, HealthStateTransitionsAndDerivation) {
    auto& obs = ObservabilityManager::instance();
    obs.set_health_state(DaemonHealthState::Starting);
    EXPECT_EQ(obs.health_state(), DaemonHealthState::Starting);
    EXPECT_EQ(to_string(DaemonHealthState::Starting), "STARTING");

    obs.set_health_state(DaemonHealthState::Healthy);
    EXPECT_EQ(obs.health_state(), DaemonHealthState::Healthy);
    EXPECT_EQ(to_string(DaemonHealthState::Healthy), "HEALTHY");

    obs.record_adaptation();
    EXPECT_EQ(obs.health_state(), DaemonHealthState::Degraded);
    EXPECT_EQ(to_string(DaemonHealthState::Degraded), "DEGRADED");

    obs.record_recovery();
    EXPECT_EQ(obs.health_state(), DaemonHealthState::Healthy);

    obs.update_telemetry(80.0, 12.0, 2400.0, true, true);
    EXPECT_EQ(obs.health_state(), DaemonHealthState::HardwareLimited);
    EXPECT_EQ(to_string(DaemonHealthState::HardwareLimited), "HARDWARE_LIMITED");
}

TEST(ObservabilityTest, FormatsStructuredLogEventsAsJson) {
    StructuredLogEvent evt;
    evt.timestamp_us = 1700000000000000LL;
    evt.level = arise::LogLevel::error;
    evt.health_state = DaemonHealthState::Degraded;
    evt.workload_id = "test_workload";
    evt.model_id = "patchtst";
    evt.backend = "ONNX";
    evt.event_name = "ThermalAction";
    evt.error_code = "REDUCE_INFERENCE_FREQUENCY";
    evt.current_temp_c = 76.5;
    evt.current_power_w = 9.2;
    evt.resource_control_enforced = true;

    const std::string json = evt.to_json();
    EXPECT_NE(json.find("\"health_state\": \"DEGRADED\""), std::string::npos);
    EXPECT_NE(json.find("\"workload_id\": \"test_workload\""), std::string::npos);
    EXPECT_NE(json.find("\"event\": \"ThermalAction\""), std::string::npos);
}

TEST(ObservabilityTest, RecordsMetricsAndMaintainsRingBuffer) {
    auto& obs = ObservabilityManager::instance();
    obs.record_inference(12.5);
    obs.record_inference(17.5);
    obs.record_error();
    obs.record_cancellation();

    auto snap = obs.snapshot();
    EXPECT_GT(snap.total_inferences, 0u);
    EXPECT_GT(snap.total_errors, 0u);
    EXPECT_GT(snap.total_cancellations, 0u);
    EXPECT_GT(snap.avg_latency_ms, 0.0);

    const std::string json = snap.to_json();
    EXPECT_FALSE(json.empty());
    EXPECT_NE(json.find("\"total_inferences\":"), std::string::npos);
}

TEST(ObservabilityTest, ExportsCleanStatusJson) {
    fs::path temp_dir = fs::temp_directory_path() / ("arise_obs_test_" + std::to_string(std::rand()));
    fs::create_directories(temp_dir);

    auto& obs = ObservabilityManager::instance();
    arise::hardware::SystemHardwareInventory hw_inv;
    hw_inv.cpu.architecture = "x86_64";
    hw_inv.cpu.logical_cores = 8;
    hw_inv.gpu.detected = false;
    hw_inv.npu.detected = false;
    hw_inv.memory.total_ram_bytes = 16384000ULL * 1024ULL;
    hw_inv.kernel.cgroup_v2_mounted = true;

    EXPECT_TRUE(obs.export_status_json(temp_dir.string(), hw_inv, "patchtst", "NOMINAL"));

    fs::path status_file = temp_dir / "status.json";
    EXPECT_TRUE(fs::exists(status_file));

    std::ifstream sf(status_file);
    std::string content((std::istreambuf_iterator<char>(sf)), std::istreambuf_iterator<char>());
    EXPECT_NE(content.find("\"health_state\":"), std::string::npos);
    EXPECT_NE(content.find("\"active_model_id\": \"patchtst\""), std::string::npos);

    std::error_code ec;
    fs::remove_all(temp_dir, ec);
}

TEST(ObservabilityTest, HandlesUnwriteablePersistencePathGracefully) {
    auto& obs = ObservabilityManager::instance();
    arise::hardware::SystemHardwareInventory hw_inv;
    // Attempt export to invalid/unwriteable path
    EXPECT_FALSE(obs.export_status_json("/proc/invalid_path_for_status", hw_inv, "patchtst", "NOMINAL"));
}
