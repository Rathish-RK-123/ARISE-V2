#include "arise/policy_engine.hpp"
#include "mock_cv_graph.hpp"
#include <gtest/gtest.h>

using namespace arise;

class PolicyEngineTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Mock contract
        contract_.priority_order = {"power", "fps", "accuracy", "latency"};
        contract_.model_degradation_order = {"heavy_model", "light_model"};
        contract_.policy.prediction_horizon_steps = 10;
        contract_.constraints.min_rate = 15.0;
        
        // FSM Thresholds (defaults from spec):
        // SAFE=65, WARN=70, ACTION=74, CRIT=77, HARD=80, SHUTDOWN=85
        contract_.thermal_thresholds.t_safe = 65.0;
        contract_.thermal_thresholds.t_warn = 70.0;
        contract_.thermal_thresholds.t_action = 74.0;
        contract_.thermal_thresholds.t_crit = 77.0;
        contract_.thermal_thresholds.t_hard = 80.0;
        contract_.thermal_thresholds.t_shutdown = 85.0;

        profiles_ = {
            {"heavy_model", 30.0, 10.0, 12.0, 15.0, 5.0, 6.0, 1000.0},
            {"light_model", 60.0, 5.0, 6.0, 8.0, 2.0, 2.5, 500.0}
        };

        // RC Params: T(k+1) = 0.9*T(k) + 0.1*P(k) + 0.5
        // Steady state for P=5 is T = (0.5+0.5) / 0.1 = 10. (Just dummy params)
        // Let's use params where steady state is sensible.
        // T(k+1) = a T(k) + b P + c
        // For P=5W, steady state = 60C.
        // If a=0.9, then b*P+c = (1-a)*60 = 6.0
        // Let b = 1.0, c = 1.0
        rc_params_ = {0.9, 1.0, 1.0};

        auto logger = std::make_shared<Logger>(LogLevel::trace);
        auto event_bus = std::make_shared<EventBus<FSMEvent>>();
        fsm_ = std::make_shared<MissionFSM>(event_bus, logger, arise::tests::get_mock_cv_graph());

        engine_ = std::make_unique<PolicyEngine>(contract_, profiles_, rc_params_, fsm_);
    }

    QoSContract contract_;
    std::vector<ModelProfile> profiles_;
    RCParams rc_params_;
    std::shared_ptr<MissionFSM> fsm_;
    std::unique_ptr<PolicyEngine> engine_;
};

TEST_F(PolicyEngineTest, NominalExecution) {
    auto decision = engine_->evaluate_tick({{"temp_cpu", 50.0}, {"power_total", 1.0}});
    EXPECT_EQ(decision.state, FSMState::NOMINAL);
    EXPECT_EQ(decision.target_model_id, "heavy_model");
    EXPECT_FALSE(decision.target_rate.has_value());
    EXPECT_FALSE(decision.shutdown_requested);
}

TEST_F(PolicyEngineTest, PredictiveDegradation) {
    // Current temp is safe (60C).
    // Power is very high (20W).
    // Steady state = (1*20 + 1) / 0.1 = 210C.
    // Prediction over 10 steps will easily exceed 74C (T_ACTION -> LIGHT_MODEL).
    // T_pred = 0.9^10 * 60 + (1 - 0.9^10) * 210 = 0.348 * 60 + 0.651 * 210 = 20.88 + 136.71 = 157C > 85C!
    // It should jump to SHUTDOWN predictively!
    
    auto decision = engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 20.0}});
    EXPECT_EQ(decision.state, FSMState::SHUTDOWN);
    EXPECT_EQ(decision.target_model_id, "light_model"); // Lightest model in shutdown state
    EXPECT_TRUE(decision.shutdown_requested);
}

TEST_F(PolicyEngineTest, HardThermalViolation) {
    // Force current temperature to 75C (which is > T_ACTION=74).
    // Even with low power, max(T_current, T_pred) will be >= 75C.
    // FSM should go to LIGHT_MODEL (State 2).
    auto decision = engine_->evaluate_tick({{"temp_cpu", 75.0}, {"power_total", 0.0}});
    EXPECT_EQ(decision.state, FSMState::LIGHT_MODEL);
    EXPECT_EQ(decision.target_model_id, "light_model");
    EXPECT_FALSE(decision.target_rate.has_value());
}

TEST_F(PolicyEngineTest, RateReducedAndEmergency) {
    // 78C > T_CRIT (77) -> RATE_REDUCED
    auto dec1 = engine_->evaluate_tick({{"temp_cpu", 78.0}, {"power_total", 0.0}});
    EXPECT_EQ(dec1.state, FSMState::RATE_REDUCED);
    EXPECT_TRUE(dec1.target_rate.has_value());
    EXPECT_EQ(dec1.target_rate.value(), 15.0);

    // 81C > T_HARD (80) -> EMERGENCY
    auto dec2 = engine_->evaluate_tick({{"temp_cpu", 81.0}, {"power_total", 0.0}});
    EXPECT_EQ(dec2.state, FSMState::EMERGENCY);
    EXPECT_TRUE(dec2.target_rate.has_value());
    EXPECT_DOUBLE_EQ(dec2.target_rate.value(), 1.5); // std::max(1.0, 15.0 * 0.1)
}

TEST_F(PolicyEngineTest, EmergencyFPSFormulaParameterized) {
    // Prove that EMERGENCY target_rate is parameterically derived, not hardcoded
    contract_.constraints.min_rate = 30.0;
    engine_ = std::make_unique<PolicyEngine>(contract_, profiles_, rc_params_, fsm_);
    
    // Jump straight to EMERGENCY
    auto decision = engine_->evaluate_tick({{"temp_cpu", 81.0}, {"power_total", 0.0}});
    EXPECT_EQ(decision.state, FSMState::EMERGENCY);
    EXPECT_TRUE(decision.target_rate.has_value());
    EXPECT_DOUBLE_EQ(decision.target_rate.value(), 3.0); // std::max(1.0, 30.0 * 0.1) = 3.0
}
