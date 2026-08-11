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

        engine_ = std::make_unique<PolicyEngine>(contract_, profiles_, rc_params_, fsm_, logger);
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

TEST_F(PolicyEngineTest, AccurateModelSharpRiseNotSuppressed) {
    // Spec §8.4 Test: Historically ACCURATE model predicts a genuine sharp rise.
    // Seed rolling window with 5 highly accurate predictions (error = 0.5C <= 3.0C threshold).
    for (int i = 0; i < 5; ++i) {
        engine_->record_prediction_eval(60.0, 60.5);
    }
    EXPECT_NEAR(engine_->get_mean_prediction_error(), 0.5, 1e-4);
    EXPECT_FALSE(engine_->is_recalibration_needed());

    // Current temp is safe (60.0C < T_WARN=70.0C).
    // Genuine high power event (P = 7.5W, steady state = 85.0C).
    // Prediction over 10 steps = 76.28C (> T_ACTION 74.0C).
    // Since mean error (0.5C) <= 3.0C and T_pred (76.28C) <= 120.0C,
    // the REAL prediction is used directly (NOT conservative fallback)!
    auto decision = engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 7.5}});

    EXPECT_EQ(decision.state, FSMState::LIGHT_MODEL);
    EXPECT_EQ(decision.target_model_id, "light_model");
    EXPECT_FALSE(decision.shutdown_requested);
    EXPECT_FALSE(engine_->is_recalibration_needed());
}

TEST_F(PolicyEngineTest, InaccurateModelTriggersFallbackAndRecalibrationFlag) {
    // Spec §8.4 Test: Historically INACCURATE model (mean error > 3.0C).
    // Seed rolling window with 5 inaccurate predictions (error = 4.0C > 3.0C threshold).
    for (int i = 0; i < 5; ++i) {
        engine_->record_prediction_eval(60.0, 64.0);
    }
    EXPECT_NEAR(engine_->get_mean_prediction_error(), 4.0, 1e-4);

    // Call evaluate_tick. Since mean error (4.0C) > 3.0C threshold, health check fails!
    // System falls back to conservative estimate T_now + 5.0C = 65.0C.
    // 65.0C < T_WARN (70.0C), so state remains NOMINAL, and recalibration flag is set!
    auto decision = engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 7.5}});

    EXPECT_EQ(decision.state, FSMState::NOMINAL);
    EXPECT_EQ(decision.target_model_id, "heavy_model");
    EXPECT_TRUE(engine_->is_recalibration_needed());
}

TEST_F(PolicyEngineTest, HardCeilingExceededTriggersFallbackAndRecalibrationFlag) {
    // Spec §8.4 Test: Physical implausibility ceiling (T_pred > 120.0C).
    // Seed accurate rolling window (error = 0.2C).
    for (int i = 0; i < 5; ++i) {
        engine_->record_prediction_eval(60.0, 60.2);
    }

    // Implausible power input (200W) results in raw prediction ~1300C > 120C ceiling.
    // Triggers fallback to T_now + 5.0C = 65.0C and sets recalibration flag!
    auto decision = engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 200.0}});

    EXPECT_EQ(decision.state, FSMState::NOMINAL);
    EXPECT_EQ(decision.target_model_id, "heavy_model");
    EXPECT_TRUE(engine_->is_recalibration_needed());
}

TEST_F(PolicyEngineTest, TickDrivenPendingPredictionsQueueAndRollingError) {
    // Contract prediction_horizon_steps is h = 10.
    // Drive 10 initial ticks at temp_cpu = 60.0C, power = 1.0W (steady state = 20.0C).
    // For each tick 0..9, raw_pred = 0.9^10 * 60 + (1 - 0.9^10) * 20 = 20.92 + 13.03 = 33.95C.
    // The pending_predictions_ queue fills up to size 10.
    for (int tick = 0; tick < 10; ++tick) {
        engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 1.0}});
        // Until tick 10 arrives, no prediction has matured yet.
        EXPECT_EQ(engine_->get_mean_prediction_error(), 0.0);
    }

    // Tick 10: Actual temperature arrives as 60.0C.
    // The prediction matured from tick 0 (raw_pred_0 = 33.95C).
    // Error computed by evaluate_tick: |60.0 - 33.95| = 26.05C > 3.0C threshold!
    auto decision = engine_->evaluate_tick({{"temp_cpu", 60.0}, {"power_total", 1.0}});

    EXPECT_NEAR(engine_->get_mean_prediction_error(), 26.05, 0.1);
    EXPECT_TRUE(engine_->is_recalibration_needed());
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
