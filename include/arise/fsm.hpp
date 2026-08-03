#pragma once

#include "arise/phase1.hpp"
#include <chrono>
#include <functional>
#include <memory>

namespace arise {

enum class FSMState {
    NOMINAL = 0,
    MODEL_ADAPTED = 1,
    LIGHT_MODEL = 2,
    RATE_REDUCED = 3,
    EMERGENCY = 4,
    SHUTDOWN = 5
};

inline const char* to_string(FSMState state) noexcept {
    switch (state) {
        case FSMState::NOMINAL: return "NOMINAL";
        case FSMState::MODEL_ADAPTED: return "MODEL_ADAPTED";
        case FSMState::LIGHT_MODEL: return "LIGHT_MODEL";
        case FSMState::RATE_REDUCED: return "RATE_REDUCED";
        case FSMState::EMERGENCY: return "EMERGENCY";
        case FSMState::SHUTDOWN: return "SHUTDOWN";
    }
    return "UNKNOWN";
}

struct FSMEvent {
    enum class Type {
        StateChanged
    };
    Type type;
    FSMState old_state;
    FSMState new_state;
    double current_temperature;
};

// Clock abstraction to allow deterministic testing of dwell times.
// Production code uses std::chrono::steady_clock; tests inject a fake.
using ClockFn = std::function<std::chrono::steady_clock::time_point()>;

class MissionFSM {
public:
    // Production constructor: uses real steady_clock
    MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
               std::shared_ptr<Logger> logger);

    // Test constructor: inject a clock function for deterministic time control
    MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
               std::shared_ptr<Logger> logger,
               ClockFn clock);

    // Feed a new temperature reading into the FSM.
    // Spec §9.1: upward transitions (degradation) are immediate.
    // Recovery transitions step down one state and require dwell time.
    void update_temperature(double temp_celsius);

    [[nodiscard]] FSMState current_state() const noexcept { return current_state_; }

    // Thresholds from spec §9.1 Table — exposed for testing and ContractParser validation
    static constexpr double T_SAFE     = 65.0;
    static constexpr double T_WARN     = 70.0;
    static constexpr double T_ACTION   = 74.0;
    static constexpr double T_CRIT     = 77.0;
    static constexpr double T_HARD     = 80.0;
    static constexpr double T_SHUTDOWN = 85.0;

private:
    FSMState compute_escalation_target(double temp) const;
    bool check_recovery(double temp) const;
    FSMState compute_recovery_target() const;
    std::chrono::seconds dwell_time_for(FSMState state) const;
    void transition_to(FSMState new_state, double temp);

    std::shared_ptr<EventBus<FSMEvent>> event_bus_;
    std::shared_ptr<Logger> logger_;
    ClockFn clock_;

    FSMState current_state_{FSMState::NOMINAL};
    std::chrono::steady_clock::time_point last_transition_time_;
};

} // namespace arise
