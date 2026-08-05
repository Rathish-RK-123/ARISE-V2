#include <gtest/gtest.h>
#include "arise/wal/workload_plugin.hpp"
#include "arise/fsm.hpp"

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
    
    void run_calibration_harness() override {}
    ResourceProfile resource_profile() const override { return {0, 0, {}}; }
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
