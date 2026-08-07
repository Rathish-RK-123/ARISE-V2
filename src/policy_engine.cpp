#include "arise/policy_engine.hpp"
#include <algorithm>
#include <cmath>

namespace arise {

PolicyEngine::PolicyEngine(const QoSContract& contract,
                           const std::vector<ModelProfile>& profiles,
                           const RCParams& rc_params,
                           std::shared_ptr<MissionFSM> fsm)
    : contract_(contract), rc_params_(rc_params), fsm_(std::move(fsm)) {

    // Store ordered models based on contract's model_degradation_order
    for (const auto& pid : contract.model_degradation_order) {
        auto it = std::find_if(profiles.begin(), profiles.end(), [&](const ModelProfile& p) {
            return p.model_id == pid;
        });
        if (it != profiles.end()) {
            ordered_models_.push_back(pid);
        }
    }
    
    if (ordered_models_.empty() && !profiles.empty()) {
        for (const auto& p : profiles) {
            ordered_models_.push_back(p.model_id);
        }
    }
    
    // Lightest model is the last in the priority order (which implies degradation sequence)
    if (!ordered_models_.empty()) {
        lightest_model_ = ordered_models_.back();
    }
}

double PolicyEngine::predict_temperature(const wal::TelemetrySnapshot& snap) const {
    double current_temp = snap.count("temp_cpu") ? snap.at("temp_cpu") : 0.0;
    double current_power = snap.count("power_total") ? snap.at("power_total") : 0.0;

    int h = contract_.policy.prediction_horizon_steps;
    if (h <= 0) return current_temp;

    // T(k+1) = a*T(k) + b*P(k) + c
    // Closed form for h steps assuming constant P:
    // T(k+h) = a^h * T(k) + (b*P + c) * (1 - a^h) / (1 - a)
    // If a == 1, T(k+h) = T(k) + h * (b*P + c)
    double a = rc_params_.a;
    double b = rc_params_.b;
    double c = rc_params_.c;

    if (std::abs(a - 1.0) < 1e-6) {
        return current_temp + h * (b * current_power + c);
    } else {
        double a_h = std::pow(a, h);
        double steady_state = (b * current_power + c) / (1.0 - a);
        return a_h * current_temp + (1.0 - a_h) * steady_state;
    }
}

PolicyDecision PolicyEngine::evaluate_tick(const wal::TelemetrySnapshot& snap) {
    double current_temp = snap.count("temp_cpu") ? snap.at("temp_cpu") : 0.0;
    double t_pred = predict_temperature(snap);
    double worst_case_temp = std::max(current_temp, t_pred);

    // Update FSM with the worst-case telemetry
    wal::TelemetrySnapshot worst_snap = snap;
    worst_snap["temp_cpu"] = worst_case_temp;
    fsm_->update_telemetry(worst_snap);

    FSMState state = fsm_->current_state();
    
    PolicyDecision decision;
    decision.state = state;
    decision.shutdown_requested = false;
    decision.target_rate = std::nullopt; // Unlimited by default
    
    if (ordered_models_.empty()) {
        decision.target_model_id = ""; // Should not happen with valid contract
        return decision;
    }

    if (state == FSMState::NOMINAL) {
        decision.target_model_id = ordered_models_.front();
    } else if (state == FSMState::MODEL_ADAPTED) {
        if (ordered_models_.size() > 1) {
            decision.target_model_id = ordered_models_[1];
        } else {
            decision.target_model_id = ordered_models_.front();
        }
    } else if (state == FSMState::LIGHT_MODEL) {
        decision.target_model_id = lightest_model_;
    } else if (state == FSMState::RATE_REDUCED) {
        decision.target_model_id = lightest_model_;
        decision.target_rate = contract_.constraints.min_rate;
    } else if (state == FSMState::EMERGENCY) {
        decision.target_model_id = lightest_model_;
        decision.target_rate = std::max(1.0, contract_.constraints.min_rate * 0.1);
    } else if (state == FSMState::SHUTDOWN) {
        decision.target_model_id = lightest_model_;
        decision.target_rate = 0.0;
        decision.shutdown_requested = true;
    }

    return decision;
}

} // namespace arise
