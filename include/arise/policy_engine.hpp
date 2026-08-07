#pragma once

#include "arise/contract.hpp"
#include "arise/calibration.hpp"
#include "arise/fsm.hpp"
#include "arise/wal/workload_plugin.hpp"
#include <string>
#include <vector>
#include <memory>
#include <optional>

namespace arise {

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
                 std::shared_ptr<MissionFSM> fsm);

    // Run the control loop logic
    PolicyDecision evaluate_tick(const wal::TelemetrySnapshot& snap);

    // Predicts temperature h steps into the future
    double predict_temperature(const wal::TelemetrySnapshot& snap) const;

private:
    const QoSContract& contract_;
    RCParams rc_params_;
    std::shared_ptr<MissionFSM> fsm_;

    // Sorted by priority/power efficiency from the contract
    std::vector<std::string> ordered_models_;
    std::string lightest_model_;
};

} // namespace arise
