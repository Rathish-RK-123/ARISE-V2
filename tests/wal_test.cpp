#include <gtest/gtest.h>
#include "arise/wal/workload_plugin.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/fsm.hpp"
#include <filesystem>

using namespace arise;
using namespace arise::wal;
using namespace std::chrono_literals;

class FakeClock {
public:
    std::chrono::steady_clock::time_point now() const { return now_; }
    void advance(std::chrono::seconds s) { now_ += s; }
private:
    std::chrono::steady_clock::time_point now_ = std::chrono::steady_clock::time_point(0s);
};

class SyntheticPlugin : public WorkloadPlugin {
public:
    std::string plugin_name() const override { return "synthetic"; }
    
    std::vector<MetricDef> declared_metrics() const override {
        return { {"queue_depth", MetricType::Rate, "items"} };
    }
    
    StateGraph state_graph() const override {
        StateGraph graph;
        graph.initial_state = "IDLE";
        
        auto esc = [](const std::string& target, double thresh) {
            return StateTransition{target, [thresh](const TelemetrySnapshot& t) {
                return t.count("queue_depth") && t.at("queue_depth") >= thresh;
            }, nullptr, 0};
        };
        auto rec = [](const std::string& target, double thresh, int dwell) {
            return StateTransition{target, nullptr, [thresh](const TelemetrySnapshot& t) {
                return t.count("queue_depth") && t.at("queue_depth") < thresh;
            }, dwell};
        };

        StateNode idle{"IDLE", {esc("PROCESSING", 10.0)}, {}, {}};
        StateNode processing{"PROCESSING", {esc("OVERLOAD", 100.0)}, {rec("IDLE", 5.0, 5)}, {}};
        StateNode overload{"OVERLOAD", {}, {rec("PROCESSING", 50.0, 10)}, {}};

        graph.nodes["IDLE"] = idle;
        graph.nodes["PROCESSING"] = processing;
        graph.nodes["OVERLOAD"] = overload;
        
        return graph;
    }
    
    void register_actions(ActionRegistry& registry) override {
        registry.register_action("drop_packet", [](const std::any& arg) {
            // Action impl
        });
        registry.register_action("spawn_worker", [](const std::any& arg) {
            // Action impl
        });
    }
    
    std::vector<double> run_calibration_harness(const std::string& model_id, size_t sample_count) override { return {}; }
    ResourceProfile resource_profile() const override { return {0, 0, {}}; }
    bool configure(const std::string& config_json) override { return true; }
    std::vector<std::string> supported_telemetry_keys() const override { return {}; }
    std::map<std::string, std::string> default_qos_hints() const override { return {}; }
    std::shared_ptr<arise::backend::IBackendEngine> create_backend(const std::string& backend_name) override { return nullptr; }
};

TEST(WALTest, ActionRegistryExecution) {
    ActionRegistry registry;
    SyntheticPlugin plugin;
    plugin.register_actions(registry);
    
    // Testing registry works without crashing
    registry.execute("drop_packet", 1);
    registry.execute("spawn_worker", "arg");
}

TEST(WALTest, SyntheticFSMExecution) {
    SyntheticPlugin plugin;
    auto bus = std::make_shared<EventBus<FSMEvent>>();
    auto logger = std::make_shared<Logger>(LogLevel::trace);
    FakeClock clock;
    
    MissionFSM fsm(bus, logger, [&clock]() { return clock.now(); }, plugin.state_graph());
    
    EXPECT_EQ(fsm.current_state().val, "IDLE");
    
    // 1. Escalate IDLE -> PROCESSING (queue >= 10)
    fsm.update_telemetry({{"queue_depth", 15.0}});
    EXPECT_EQ(fsm.current_state().val, "PROCESSING");
    
    // 2. Escalate PROCESSING -> OVERLOAD (queue >= 100)
    fsm.update_telemetry({{"queue_depth", 105.0}});
    EXPECT_EQ(fsm.current_state().val, "OVERLOAD");
    
    // 3. Recovery Blocked by Hysteresis (queue < 50, but dwell < 10s)
    fsm.update_telemetry({{"queue_depth", 20.0}});
    EXPECT_EQ(fsm.current_state().val, "OVERLOAD");
    
    // 4. Recovery Succeeds after dwell time
    clock.advance(10s);
    fsm.update_telemetry({{"queue_depth", 20.0}});
    EXPECT_EQ(fsm.current_state().val, "PROCESSING");
    
    // 5. Recovery to IDLE
    fsm.update_telemetry({{"queue_depth", 0.0}});
    EXPECT_EQ(fsm.current_state().val, "PROCESSING"); // Blocked by dwell (5s)
    
    clock.advance(5s);
    fsm.update_telemetry({{"queue_depth", 0.0}});
    EXPECT_EQ(fsm.current_state().val, "IDLE");
}

TEST(WALTest, CVPluginActionPayloads) {
    auto logger = std::make_shared<Logger>(LogLevel::trace);
    PluginManager manager(logger);
    
    std::string plugin_dir;
    if (std::filesystem::exists("arise_plugin_cv.so")) plugin_dir = ".";
    else if (std::filesystem::exists("../arise_plugin_cv.so")) plugin_dir = "..";
    else if (std::filesystem::exists("../../arise_plugin_cv.so")) plugin_dir = "../..";
    else if (std::filesystem::exists("plugins/arise_plugin_cv.so")) plugin_dir = "plugins";
    else plugin_dir = "."; // Fallback, though discovery might fail
    
    manager.discover_plugins(plugin_dir);
    auto plugin = manager.activate_plugin("ComputerVision");
    if (!plugin) {
        GTEST_SKIP() << "CV Plugin not found, skipping end-to-end test";
    }
    
    ActionRegistry registry;
    plugin->register_actions(registry);
    
    // 1. Test Model Switch
    testing::internal::CaptureStdout();
    registry.execute("model_switch", std::string("resnet50"));
    std::string output = testing::internal::GetCapturedStdout();
    EXPECT_TRUE(output.find("[CV_PLUGIN] Action received: model_switch") != std::string::npos);
    EXPECT_TRUE(output.find("[CV_PLUGIN] ModelID: resnet50") != std::string::npos);
    
    // 2. Test Generic KV
    testing::internal::CaptureStdout();
    registry.execute("generic_kv", std::make_pair(std::string("night_vision"), std::string("true")));
    output = testing::internal::GetCapturedStdout();
    EXPECT_TRUE(output.find("[CV_PLUGIN] Action received: generic_kv") != std::string::npos);
    EXPECT_TRUE(output.find("[CV_PLUGIN] Key: night_vision Val: true") != std::string::npos);
    
    // 3. Test malformed payload
    testing::internal::CaptureStdout();
    registry.execute("model_switch", 42); // Should reject, not crash
    output = testing::internal::GetCapturedStdout();
    EXPECT_TRUE(output.find("[CV_PLUGIN]") == std::string::npos);
}
