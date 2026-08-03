#include "arise/policy_engine.hpp"
#include <algorithm>
#include <cmath>

namespace arise {

PolicyEngine::PolicyEngine(const QoSContract& contract,
                           const std::vector<ModelProfile>& profiles,
                           const RCParams& rc_params,
                           std::shared_ptr<MissionFSM> fsm)
    : contract_(contract), rc_params_(rc_params), fsm_(std::move(fsm)) {

    // Store ordered models based on contract's priority_order
    for (const auto& pid : contract.priority_order) {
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

double PolicyEngine::predict_temperature(double current_temp, double current_power) const {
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

PolicyDecision PolicyEngine::evaluate_tick(double current_temp, double current_power) {
    double t_pred = predict_temperature(current_temp, current_power);
    double worst_case_temp = std::max(current_temp, t_pred);

    // Update FSM with the worst-case temperature
    fsm_->update_temperature(worst_case_temp);

    FSMState state = fsm_->current_state();
    
    PolicyDecision decision;
    decision.state = state;
    decision.shutdown_requested = false;
    decision.target_fps = std::nullopt; // Unlimited by default
    
    if (ordered_models_.empty()) {
        decision.target_model_id = ""; // Should not happen with valid contract
        return decision;
    }

    switch (state) {
        case FSMState::NOMINAL:
            decision.target_model_id = ordered_models_.front();
            break;
            
        case FSMState::MODEL_ADAPTED:
            if (ordered_models_.size() > 1) {
                // Step down to the next model (index 1)
                decision.target_model_id = ordered_models_[1];
            } else {
                decision.target_model_id = ordered_models_.front();
            }
            break;
            
        case FSMState::LIGHT_MODEL:
            decision.target_model_id = lightest_model_;
            break;
            
        case FSMState::RATE_REDUCED:
            decision.target_model_id = lightest_model_;
            decision.target_fps = contract_.constraints.min_fps;
            break;
            
        case FSMState::EMERGENCY:
            decision.target_model_id = lightest_model_;
            decision.target_fps = 1.0; // Hardcoded extreme throttle
            break;
            
        case FSMState::SHUTDOWN:
            decision.target_model_id = lightest_model_;
            decision.target_fps = 0.0;
            decision.shutdown_requested = true;
            break;
    }

    return decision;
}

} // namespace arise
