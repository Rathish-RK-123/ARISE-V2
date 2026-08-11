#include "arise/wal/workload_plugin.hpp"
#include "arise/fsm.hpp"
#include <gtest/gtest.h>
#include <memory>
#include <chrono>

using namespace arise;

class SyntheticQueueWorkloadPlugin : public wal::WorkloadPlugin {
public:
    std::string plugin_name() const override { return "SyntheticQueuePlugin"; }

    std::vector<wal::MetricDef> declared_metrics() const override {
        return {{"queue_depth", wal::MetricType::Custom, "items"}};
    }

    wal::StateGraph state_graph() const override {
        wal::StateGraph graph;
        graph.initial_state = "LOW";

        // Node 1: LOW
        wal::StateNode low;
        low.name = "LOW";
        wal::StateTransition to_med;
        to_med.target_state = "MEDIUM";
        to_med.escalation_condition = [](const wal::TelemetrySnapshot& snap) {
            return snap.count("queue_depth") && snap.at("queue_depth") > 50.0;
        };
        low.escalations.push_back(to_med);
        graph.nodes["LOW"] = low;

        // Node 2: MEDIUM
        wal::StateNode med;
        med.name = "MEDIUM";
        wal::StateTransition to_high;
        to_high.target_state = "HIGH";
        to_high.escalation_condition = [](const wal::TelemetrySnapshot& snap) {
            return snap.count("queue_depth") && snap.at("queue_depth") > 100.0;
        };
        med.escalations.push_back(to_high);

        wal::StateTransition back_low;
        back_low.target_state = "LOW";
        back_low.dwell_time_s = 5;
        back_low.recovery_condition = [](const wal::TelemetrySnapshot& snap) {
            return snap.count("queue_depth") && snap.at("queue_depth") <= 30.0;
        };
        med.recoveries.push_back(back_low);
        graph.nodes["MEDIUM"] = med;

        // Node 3: HIGH
        wal::StateNode high;
        high.name = "HIGH";
        wal::StateTransition back_med;
        back_med.target_state = "MEDIUM";
        back_med.dwell_time_s = 10;
        back_med.recovery_condition = [](const wal::TelemetrySnapshot& snap) {
            return snap.count("queue_depth") && snap.at("queue_depth") <= 75.0;
        };
        high.recoveries.push_back(back_med);
        graph.nodes["HIGH"] = high;

        return graph;
    }

    void register_actions(wal::ActionRegistry& /*registry*/) override {}
    std::vector<double> run_calibration_harness(const std::string& /*model_id*/, size_t /*sample_count*/) override { return {}; }
    wal::ResourceProfile resource_profile() const override { return {1024, 1024, {"CPU"}}; }
    bool configure(const std::string& /*config_json*/) override { return true; }
    std::vector<std::string> supported_telemetry_keys() const override { return {"queue_depth"}; }
    std::map<std::string, std::string> default_qos_hints() const override { return {}; }
    std::shared_ptr<backend::IBackendEngine> create_backend(const std::string& /*backend_name*/) override { return nullptr; }
};

class SyntheticPluginFSMTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::trace);
        event_bus_ = std::make_shared<EventBus<FSMEvent>>();
        plugin_ = std::make_shared<SyntheticQueueWorkloadPlugin>();
        
        sim_now_ = std::chrono::steady_clock::now();
        clock_fn_ = [this]() { return sim_now_; };
        
        fsm_ = std::make_unique<MissionFSM>(
            event_bus_, logger_, clock_fn_, plugin_->state_graph());
    }

    void advance_seconds(int sec) {
        sim_now_ += std::chrono::seconds(sec);
    }

    std::shared_ptr<Logger> logger_;
    std::shared_ptr<EventBus<FSMEvent>> event_bus_;
    std::shared_ptr<SyntheticQueueWorkloadPlugin> plugin_;
    std::chrono::steady_clock::time_point sim_now_;
    ClockFn clock_fn_;
    std::unique_ptr<MissionFSM> fsm_;
};

TEST_F(SyntheticPluginFSMTest, MissionFSMWalksNonCVGraphByCustomMetric) {
    // 1. Initial State: LOW
    EXPECT_EQ(fsm_->current_state().val, "LOW");

    // 2. Queue depth = 20 (normal): stay in LOW
    fsm_->update_telemetry({{"queue_depth", 20.0}});
    EXPECT_EQ(fsm_->current_state().val, "LOW");

    // 3. Queue depth spikes to 60 (> 50): Escalates LOW -> MEDIUM immediately
    fsm_->update_telemetry({{"queue_depth", 60.0}});
    EXPECT_EQ(fsm_->current_state().val, "MEDIUM");

    // 4. Queue depth spikes to 120 (> 100): Escalates MEDIUM -> HIGH immediately
    fsm_->update_telemetry({{"queue_depth", 120.0}});
    EXPECT_EQ(fsm_->current_state().val, "HIGH");

    // 5. Queue depth drops to 70 (<= 75): Recovery condition met, but dwell time 10s NOT elapsed
    fsm_->update_telemetry({{"queue_depth", 70.0}});
    EXPECT_EQ(fsm_->current_state().val, "HIGH"); // Blocked by dwell time

    advance_seconds(9);
    fsm_->update_telemetry({{"queue_depth", 70.0}});
    EXPECT_EQ(fsm_->current_state().val, "HIGH"); // 9s < 10s dwell time

    // 6. Advance to 10s dwell time: Recover HIGH -> MEDIUM
    advance_seconds(1);
    fsm_->update_telemetry({{"queue_depth", 70.0}});
    EXPECT_EQ(fsm_->current_state().val, "MEDIUM");

    // 7. Queue depth drops to 20 (<= 30): Recovery MEDIUM -> LOW requires 5s dwell time
    fsm_->update_telemetry({{"queue_depth", 20.0}});
    EXPECT_EQ(fsm_->current_state().val, "MEDIUM");

    advance_seconds(5);
    fsm_->update_telemetry({{"queue_depth", 20.0}});
    EXPECT_EQ(fsm_->current_state().val, "LOW");
}
