#include <gtest/gtest.h>

#include "arise/wal/plugin_abi.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <thread>
#include <unistd.h>

namespace {

std::filesystem::path plugin_library_path() {
#ifdef ARISE_ROBOTICS_PLUGIN_PATH
    const std::filesystem::path configured_plugin(ARISE_ROBOTICS_PLUGIN_PATH);
    if (std::filesystem::is_regular_file(configured_plugin)) return configured_plugin;
#endif
    return {};
}

std::map<std::string, std::string> profile_hints(ARISEPluginHandle* plugin) {
    CQoSHint* hints = nullptr;
    const size_t count = arise_plugin_get_default_qos_hints(plugin, &hints);
    std::map<std::string, std::string> result;
    if (hints != nullptr) {
        for (size_t index = 0; index < count; ++index) {
            if (hints[index].key != nullptr && hints[index].value != nullptr) result.emplace(hints[index].key, hints[index].value);
        }
    }
    arise_plugin_free_qos_hints(hints);
    return result;
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored >> resident_pages)) return 0;
    return resident_pages * static_cast<size_t>(sysconf(_SC_PAGESIZE) / 1024);
}

void assert_nominal_profile(const std::map<std::string, std::string>& hints) {
    ASSERT_EQ(hints.size(), 6U);
    EXPECT_EQ(hints.at("node_execution_rate_hz"), "100.000000");
    EXPECT_EQ(hints.at("sensor_update_rate_hz"), "100.000000");
    EXPECT_EQ(hints.at("sensor_subsample_factor"), "1");
    EXPECT_EQ(hints.at("qos_reliability"), "reliable");
    EXPECT_EQ(hints.at("qos_depth"), "10");
    EXPECT_EQ(hints.at("ros2_integration"), "not_implemented");
}

} // namespace

TEST(RoboticsWorkloadTest, RepresentsDefaultProfileAndExplicitlyDeclaresNoRos2Backend) {
    const ARISEPluginManifest* manifest = arise_plugin_manifest();
    ASSERT_NE(manifest, nullptr);
    EXPECT_STREQ(manifest->supported_workload_type, "RoboticsWorkloadAbstraction");
    EXPECT_STREQ(manifest->supported_backends, "None");
    EXPECT_NE(std::string(manifest->capabilities).find("NoROS2Integration"), std::string::npos);

    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ASSERT_EQ(arise_plugin_initialize(plugin), 0);
    assert_nominal_profile(profile_hints(plugin));
    EXPECT_EQ(arise_plugin_create_backend(plugin, "ROS2"), nullptr);
    EXPECT_EQ(arise_plugin_create_backend(plugin, "ONNX"), nullptr);
    arise_plugin_destroy(plugin);
}

TEST(RoboticsWorkloadTest, GenericActionsMutateRepresentedRatesAndQosAndRecoveryRestoresThem) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    CActionPayload node_rate{};
    node_rate.type = ARISE_ACTION_RATE_CHANGE;
    node_rate.data.rate_change.target_rate = 25.0F;
    arise_plugin_execute_action(plugin, "REDUCE_NODE_RATE", &node_rate);
    CActionPayload subsample{};
    subsample.type = ARISE_ACTION_QUALITY_SCALE;
    subsample.data.quality_scale.scale = 2.0F;
    arise_plugin_execute_action(plugin, "SUBSAMPLE_SENSOR_TOPICS", &subsample);
    arise_plugin_execute_action(plugin, "LOWER_QOS_RELIABILITY_DEPTH", nullptr);
    const auto degraded = profile_hints(plugin);
    EXPECT_EQ(degraded.at("node_execution_rate_hz"), "25.000000");
    EXPECT_EQ(degraded.at("sensor_update_rate_hz"), "50.000000");
    EXPECT_EQ(degraded.at("sensor_subsample_factor"), "2");
    EXPECT_EQ(degraded.at("qos_reliability"), "best_effort");
    EXPECT_EQ(degraded.at("qos_depth"), "2");
    // These are exact profile cost effects: 75% fewer represented node cycles,
    // 50% fewer sensor deliveries, and an 80% smaller declared QoS depth.  No
    // external ROS execution or resource saving is claimed.
    EXPECT_DOUBLE_EQ(std::stod(degraded.at("node_execution_rate_hz")) / 100.0, 0.25);
    EXPECT_DOUBLE_EQ(std::stod(degraded.at("sensor_update_rate_hz")) / 100.0, 0.5);
    EXPECT_DOUBLE_EQ(std::stod(degraded.at("qos_depth")) / 10.0, 0.2);

    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    assert_nominal_profile(profile_hints(plugin));
    arise_plugin_destroy(plugin);
}

TEST(RoboticsWorkloadTest, ProfileSnapshotsRemainNonBlockingDuringConcurrentActionsAndRssStable) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    (void)profile_hints(plugin); // warm the C allocation/free path before RSS sampling.
    const size_t rss_after_warmup = process_rss_kib();
    std::atomic<bool> keep_running{true};
    std::atomic<size_t> actions{0};
    std::thread mutator([&] {
        CActionPayload rate{};
        rate.type = ARISE_ACTION_RATE_CHANGE;
        rate.data.rate_change.target_rate = 25.0F;
        CActionPayload subsample{};
        subsample.type = ARISE_ACTION_QUALITY_SCALE;
        subsample.data.quality_scale.scale = 2.0F;
        while (keep_running.load(std::memory_order_relaxed)) {
            arise_plugin_execute_action(plugin, "REDUCE_NODE_RATE", &rate);
            arise_plugin_execute_action(plugin, "SUBSAMPLE_SENSOR_TOPICS", &subsample);
            arise_plugin_execute_action(plugin, "LOWER_QOS_RELIABILITY_DEPTH", nullptr);
            arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
            actions.fetch_add(4, std::memory_order_relaxed);
        }
    });
    double maximum_control_tick_ms = 0.0;
    for (size_t iteration = 0; iteration < 4000; ++iteration) {
        const auto started = std::chrono::steady_clock::now();
        const auto hints = profile_hints(plugin);
        ASSERT_EQ(hints.at("ros2_integration"), "not_implemented");
        maximum_control_tick_ms = std::max(maximum_control_tick_ms,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count());
    }
    keep_running.store(false, std::memory_order_relaxed);
    mutator.join();
    const size_t rss_after_repeated = process_rss_kib();
    const size_t growth = rss_after_repeated > rss_after_warmup ? rss_after_repeated - rss_after_warmup : 0;
    std::cout << "Robotics profile async/RSS: actions=" << actions.load() << ", warm=" << rss_after_warmup
              << " KiB, after 4000 snapshots=" << rss_after_repeated << " KiB, growth=" << growth
              << " KiB, max control tick=" << maximum_control_tick_ms << " ms\n";
    EXPECT_GT(actions.load(), 0U);
    EXPECT_LT(maximum_control_tick_ms, 200.0);
    EXPECT_LT(growth, 4096U);
    arise_plugin_destroy(plugin);
}

TEST(RoboticsWorkloadTest, DynamicCAbiHasOwnedProfileOutputsAndNoPretendModelBackend) {
    const auto plugin_path = plugin_library_path();
    ASSERT_FALSE(plugin_path.empty());
    void* library = dlopen(plugin_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr) << dlerror();
    const auto create = reinterpret_cast<decltype(&arise_plugin_create)>(dlsym(library, "arise_plugin_create"));
    const auto destroy = reinterpret_cast<decltype(&arise_plugin_destroy)>(dlsym(library, "arise_plugin_destroy"));
    const auto initialize = reinterpret_cast<decltype(&arise_plugin_initialize)>(dlsym(library, "arise_plugin_initialize"));
    const auto get_hints = reinterpret_cast<decltype(&arise_plugin_get_default_qos_hints)>(dlsym(library, "arise_plugin_get_default_qos_hints"));
    const auto free_hints = reinterpret_cast<decltype(&arise_plugin_free_qos_hints)>(dlsym(library, "arise_plugin_free_qos_hints"));
    const auto get_metrics = reinterpret_cast<decltype(&arise_plugin_get_metrics)>(dlsym(library, "arise_plugin_get_metrics"));
    const auto free_metrics = reinterpret_cast<decltype(&arise_plugin_free_metrics)>(dlsym(library, "arise_plugin_free_metrics"));
    const auto get_graph = reinterpret_cast<decltype(&arise_plugin_get_graph)>(dlsym(library, "arise_plugin_get_graph"));
    const auto free_graph = reinterpret_cast<decltype(&arise_plugin_free_graph)>(dlsym(library, "arise_plugin_free_graph"));
    const auto get_resources = reinterpret_cast<decltype(&arise_plugin_get_resources)>(dlsym(library, "arise_plugin_get_resources"));
    const auto free_resources = reinterpret_cast<decltype(&arise_plugin_free_resources)>(dlsym(library, "arise_plugin_free_resources"));
    const auto create_backend = reinterpret_cast<decltype(&arise_plugin_create_backend)>(dlsym(library, "arise_plugin_create_backend"));
    const auto load_model = reinterpret_cast<decltype(&arise_plugin_backend_load_model)>(dlsym(library, "arise_plugin_backend_load_model"));
    const auto infer = reinterpret_cast<decltype(&arise_plugin_backend_infer)>(dlsym(library, "arise_plugin_backend_infer"));
    ASSERT_NE(create, nullptr); ASSERT_NE(destroy, nullptr); ASSERT_NE(initialize, nullptr);
    ASSERT_NE(get_hints, nullptr); ASSERT_NE(free_hints, nullptr); ASSERT_NE(get_metrics, nullptr); ASSERT_NE(free_metrics, nullptr);
    ASSERT_NE(get_graph, nullptr); ASSERT_NE(free_graph, nullptr); ASSERT_NE(get_resources, nullptr); ASSERT_NE(free_resources, nullptr);
    ASSERT_NE(create_backend, nullptr); ASSERT_NE(load_model, nullptr); ASSERT_NE(infer, nullptr);
    ARISEPluginHandle* plugin = create();
    ASSERT_NE(plugin, nullptr); ASSERT_EQ(initialize(plugin), 0);
    CQoSHint* hints = nullptr;
    ASSERT_EQ(get_hints(plugin, &hints), 6U); ASSERT_NE(hints, nullptr);
    EXPECT_STREQ(hints[5].key, "ros2_integration"); EXPECT_STREQ(hints[5].value, "not_implemented");
    free_hints(hints);
    CMetricDef* metrics = nullptr;
    ASSERT_EQ(get_metrics(plugin, &metrics), 5U); ASSERT_NE(metrics, nullptr);
    EXPECT_STREQ(metrics[0].name, "robotics_node_execution_rate_hz");
    free_metrics(metrics);
    CStateGraph* graph = get_graph(plugin); ASSERT_NE(graph, nullptr); EXPECT_EQ(graph->num_nodes, 4U); free_graph(graph);
    CResourceProfile* resources = get_resources(plugin); ASSERT_NE(resources, nullptr); EXPECT_EQ(resources->num_compute_units, 1U); free_resources(resources);
    EXPECT_EQ(create_backend(plugin, "ROS2"), nullptr);
    EXPECT_EQ(load_model(nullptr, "not-a-model", "not-a-path"), nullptr);
    EXPECT_EQ(infer(nullptr, nullptr, nullptr, 0, nullptr, 0), -1);
    destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(RoboticsWorkloadTest, GraphAndTelemetryThresholdsDescribeGenericRecovery) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    CStateGraph* graph = arise_plugin_get_graph(plugin);
    ASSERT_NE(graph, nullptr);
    ASSERT_EQ(graph->num_nodes, 4U);
    EXPECT_STREQ(graph->nodes[0].name, "NOMINAL");
    EXPECT_STREQ(graph->nodes[0].escalations[0].target_state, "REDUCE_NODE_RATE");
    CTelemetryMetric hot{"temp_cpu", 75.0};
    EXPECT_TRUE(arise_plugin_eval_escalation(plugin, "NOMINAL", "REDUCE_NODE_RATE", &hot, 1));
    EXPECT_TRUE(arise_plugin_eval_escalation(plugin, "NOMINAL", "SUBSAMPLE_SENSOR_TOPICS", &hot, 1));
    EXPECT_FALSE(arise_plugin_eval_escalation(plugin, "NOMINAL", "LOWER_QOS_RELIABILITY_DEPTH", &hot, 1));
    CTelemetryMetric cool{"temp_cpu", 66.0};
    EXPECT_TRUE(arise_plugin_eval_recovery(plugin, "REDUCE_NODE_RATE", "NOMINAL", &cool, 1));
    arise_plugin_free_graph(graph);
    const char** keys = nullptr;
    ASSERT_EQ(arise_plugin_get_telemetry_keys(plugin, &keys), 2U);
    ASSERT_NE(keys, nullptr); EXPECT_STREQ(keys[0], "temp_cpu"); EXPECT_STREQ(keys[1], "power_total");
    arise_plugin_free_telemetry_keys(keys);
    arise_plugin_destroy(plugin);
}
