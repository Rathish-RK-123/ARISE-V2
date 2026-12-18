#include "arise/policy_engine.hpp"
#include <algorithm>
#include <cmath>

namespace arise {

PolicyEngine::PolicyEngine(const QoSContract& contract,
                           const std::vector<ModelProfile>& profiles,
                           const RCParams& rc_params,
                           std::shared_ptr<MissionFSM> fsm,
                           std::shared_ptr<Logger> logger)
    : contract_(contract), rc_params_(rc_params), fsm_(std::move(fsm)), logger_(std::move(logger)) {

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

void PolicyEngine::record_prediction_eval(double actual_temp, double predicted_temp) {
    double err = std::abs(actual_temp - predicted_temp);
    rolling_errors_.push_back(err);
    if (rolling_errors_.size() > 5) {
        rolling_errors_.pop_front();
    }
}

double PolicyEngine::get_mean_prediction_error() const noexcept {
    if (rolling_errors_.empty()) return 0.0;
    double sum = 0.0;
    for (double e : rolling_errors_) {
        sum += e;
    }
    return sum / static_cast<double>(rolling_errors_.size());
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

diagnostics::RecoveryAction PolicyEngine::select_recovery(const diagnostics::RecoveryContext& context,
                                                         const RecoverySpec& limits) {
    using diagnostics::FaultCode;
    using diagnostics::RecoveryAction;
    if (!diagnostics::traits(context.code).recoverable || context.episodes > limits.max_episodes) {
        return RecoveryAction::Degrade;
    }
    if (context.adaptations == 0) return RecoveryAction::Adapt;

    // Reloading the backend cannot fix a broken input source or plugin.
    const bool backend_can_help = context.code != FaultCode::InputUnavailable &&
                                  context.code != FaultCode::PluginExecution;
    const bool backend = backend_can_help && context.can_restart_backend &&
                         context.backend_restarts < limits.max_backend_restarts;
    const bool workload = context.can_restart_workload && context.workload_restarts < limits.max_workload_restarts &&
                          context.code != FaultCode::AllocationFailure;
    if (!backend && !workload) return RecoveryAction::Degrade;
    // Thermal safety outranks recovery: reloading models adds load.
    if (context.thermal_critical) return RecoveryAction::Defer;
    return backend ? RecoveryAction::RestartBackend : RecoveryAction::RestartWorkload;
}

PolicyDecision PolicyEngine::evaluate_tick(const wal::TelemetrySnapshot& snap) {
    double current_temp = snap.count("temp_cpu") ? snap.at("temp_cpu") : 0.0;
    
    // Evaluate past predictions when they mature at horizon h
    int h = std::max(1, contract_.policy.prediction_horizon_steps);
    if (pending_predictions_.size() >= static_cast<size_t>(h)) {
        double past_pred = pending_predictions_.front();
        pending_predictions_.pop();
        record_prediction_eval(current_temp, past_pred);
    }

    double raw_pred = predict_temperature(snap);
    pending_predictions_.push(raw_pred);

    // Spec §8.4 Prediction Health Check:
    // 1. Hard physical implausibility ceiling: T_pred > 120.0C
    // 2. Rolling mean error threshold: mean(|T_actual - T_pred|) > 3.0C over last 5 evaluations
    constexpr double MAX_PLAUSIBLE_TEMP_C = 120.0;
    constexpr double MEAN_ERROR_THRESHOLD_C = 3.0;

    bool hard_ceiling_exceeded = (raw_pred > MAX_PLAUSIBLE_TEMP_C);
    double mean_err = get_mean_prediction_error();
    bool mean_error_exceeded = (!rolling_errors_.empty() && mean_err > MEAN_ERROR_THRESHOLD_C);

    double t_pred = raw_pred;
    if (hard_ceiling_exceeded || mean_error_exceeded) {
        recalibration_needed_ = true;
        t_pred = current_temp + 5.0; // Conservative fallback T_now + 5.0C

        if (logger_) {
            logger_->log(LogLevel::warning, "PolicyEngine",
                         "Prediction health check failed (Hard ceiling > 120C: " +
                         std::string(hard_ceiling_exceeded ? "true" : "false") +
                         ", Mean error: " + std::to_string(mean_err) + "C > 3.0C). " +
                         "Using conservative fallback T_now + 5C and flagging recalibration needed.");
        }
    }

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
    } else {
        // Plugin-defined degraded state (e.g. REDUCE_INFERENCE_FREQUENCY):
        // keep the model and lower the rate.
        decision.target_rate = contract_.constraints.min_rate;
    }

    return decision;
}

ProactiveDecision PolicyEngine::select_proactive(const ProactiveContext& context,
                                                 const predictive::PredictiveSpec& limits) {
    if (context.recovering) return {context.level, "held_during_recovery"};
    if (context.critical) return {0, "critical_workload_not_slowed"};
    if (!context.adapt_allowed) return {0, context.sustained_risk ? "risk_observed_only" : "no_risk"};
    // A step needs time to show its effect before the next one.
    if (context.sustained_risk) {
        if (context.level < 2 && context.since_change_s >= limits.horizon_s) {
            return {context.level + 1, "forecast_pressure"};
        }
        return {context.level, "forecast_pressure"};
    }
    if (context.level > 0 && context.calm_for_s >= limits.clear_s && context.since_change_s >= limits.clear_s) {
        return {context.level - 1, "calm"};
    }
    return {context.level, context.level ? "waiting_for_calm" : "no_risk"};
}

} // namespace arise
