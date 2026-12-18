#pragma once

#include "arise/contract.hpp"
#include "arise/calibration.hpp"
#include "arise/diagnostics/recovery_policy.hpp"
#include "arise/predictive/settings.hpp"
#include "arise/fsm.hpp"
#include "arise/wal/workload_plugin.hpp"
#include <string>
#include <vector>
#include <deque>
#include <queue>
#include <memory>
#include <optional>

namespace arise {

// What the proactive rule needs to know. Priority: a workload being recovered
// is left alone, then criticality, then forecast risk.
struct ProactiveContext {
    int level{0};
    bool sustained_risk{false};
    double calm_for_s{0.0};
    double since_change_s{0.0};
    bool recovering{false};
    bool critical{false};
    bool adapt_allowed{false};
};

struct ProactiveDecision {
    int level{0};
    const char* reason{"no_risk"};
};

struct PolicyDecision {
    FSMState state;
    std::string target_model_id;
    std::optional<double> target_rate;
    bool shutdown_requested;
};

class PolicyEngine {
public:
    PolicyEngine(const QoSContract& contract,
                 const std::vector<ModelProfile>& profiles,
                 const RCParams& rc_params,
                 std::shared_ptr<MissionFSM> fsm,
                 std::shared_ptr<Logger> logger = nullptr);

    // Chooses the least disruptive recovery still allowed for a fault. Pure,
    // so it also serves activation failures, before an engine instance exists.
    [[nodiscard]] static diagnostics::RecoveryAction select_recovery(const diagnostics::RecoveryContext& context,
                                                                     const RecoverySpec& limits);

    static ProactiveDecision select_proactive(const ProactiveContext& context,
                                              const predictive::PredictiveSpec& limits);

    // Run the control loop logic
    PolicyDecision evaluate_tick(const wal::TelemetrySnapshot& snap);

    // Predicts temperature h steps into the future (raw model calculation)
    double predict_temperature(const wal::TelemetrySnapshot& snap) const;

    // Spec §8.4 Prediction Health Check methods
    void record_prediction_eval(double actual_temp, double predicted_temp);
    [[nodiscard]] double get_mean_prediction_error() const noexcept;
    [[nodiscard]] bool is_recalibration_needed() const noexcept { return recalibration_needed_; }
    void reset_recalibration_flag() noexcept { recalibration_needed_ = false; }

private:
    const QoSContract& contract_;
    RCParams rc_params_;
    std::shared_ptr<MissionFSM> fsm_;
    std::shared_ptr<Logger> logger_;

    // Sorted by priority/power efficiency from the contract
    std::vector<std::string> ordered_models_;
    std::string lightest_model_;

    // Spec §8.4 Prediction Health Check state
    std::deque<double> rolling_errors_;
    std::queue<double> pending_predictions_;
    bool recalibration_needed_{false};
};

} // namespace arise
