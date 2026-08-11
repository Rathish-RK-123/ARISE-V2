#include "arise/contract.hpp"
#include "arise/fsm.hpp"
#include "arise/policy_engine.hpp"
#include "arise/logger.hpp"
#include "../tests/mock_cv_graph.hpp"
#include <iostream>
#include <memory>
#include <thread>

using namespace arise;

int main() {
    std::cout << "======================================================================\n";
    std::cout << " ARISE FSM State Cascade Demonstration (Synthetic Gradual Thermal Ramp)\n";
    std::cout << "======================================================================\n";

    auto logger = std::make_shared<Logger>(LogLevel::info);
    auto bus = std::make_shared<EventBus<FSMEvent>>();

    // Build synthetic QoS contract
    QoSContract contract;
    contract.mission = "CascadeDemo";
    contract.workload_type = "ComputerVision";
    contract.thermal_thresholds.t_safe = 65.0;
    contract.thermal_thresholds.t_warn = 70.0;
    contract.thermal_thresholds.t_action = 74.0;
    contract.thermal_thresholds.t_crit = 77.0;
    contract.thermal_thresholds.t_hard = 80.0;
    contract.thermal_thresholds.t_shutdown = 85.0;
    contract.constraints.min_rate = 5.0;
    contract.policy.control_interval_ms = 100;
    contract.policy.prediction_horizon_steps = 0; // Direct telemetry evaluation for ramp test
    contract.model_degradation_order = {"heavy", "medium", "light"};

    wal::StateGraph graph = tests::get_mock_cv_graph();
    auto fsm = std::make_shared<MissionFSM>(bus, logger, graph);

    std::vector<ModelProfile> profiles = {
        {"heavy", 30.0, 33.3, 10.0, true, 5.0, 6.0, 100},
        {"medium", 60.0, 16.6, 7.0, true, 4.0, 5.0, 100},
        {"light", 120.0, 8.3, 4.0, true, 2.0, 3.0, 100}
    };

    RCParams rc_params{1.0, 0.0, 0.0};
    PolicyEngine policy(contract, profiles, rc_params, fsm);

    // Controlled temperature ramp sequence
    struct TempStep {
        double temp;
        std::string label;
    };

    std::vector<TempStep> ramp = {
        {65.0, "Nominal operational temperature (< T_warn 70.0C)"},
        {71.5, "Crossing T_warn (70.0C) -> Cascade Step 1"},
        {75.0, "Crossing T_action (74.0C) -> Cascade Step 2"},
        {78.0, "Crossing T_crit (77.0C) -> Cascade Step 3"},
        {81.0, "Crossing T_hard (80.0C) -> Cascade Step 4"},
        {86.0, "Crossing T_shutdown (85.0C) -> Safety Layer Trip"}
    };

    for (const auto& step : ramp) {
        wal::TelemetrySnapshot snap;
        snap["temp_cpu"] = step.temp;
        snap["power_total"] = 5.0;

        PolicyDecision decision = policy.evaluate_tick(snap);
        std::string state_str = decision.state.val;
        std::string rate_str = decision.target_rate.has_value() ? std::to_string(*decision.target_rate) + " FPS" : "Unlimited";

        logger->log(LogLevel::info, "CascadeDemo",
                    "Temp: " + std::to_string(step.temp) + "C [" + step.label + "] => FSM State: " +
                    state_str + " | Active Model: " + decision.target_model_id + " | Target Rate: " + rate_str);

        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    std::cout << "======================================================================\n";
    std::cout << " FSM Cascade Demonstration Complete\n";
    std::cout << "======================================================================\n";
    return 0;
}
