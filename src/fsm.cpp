#include "arise/fsm.hpp"

#include <string>

namespace arise {

MissionFSM::MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
                       std::shared_ptr<Logger> logger)
    : MissionFSM(std::move(event_bus), std::move(logger),
                 []() { return std::chrono::steady_clock::now(); }) {}

MissionFSM::MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
                       std::shared_ptr<Logger> logger,
                       ClockFn clock)
    : event_bus_(std::move(event_bus)),
      logger_(std::move(logger)),
      clock_(std::move(clock)),
      last_transition_time_(clock_()) {}

void MissionFSM::update_temperature(double temp) {
    // SHUTDOWN is terminal — spec §9.1 state 5: "Manual restart only"
    if (current_state_ == FSMState::SHUTDOWN) {
        return;
    }

    // --- Escalation path (immediate, can skip states) ---
    // Spec §9.1: downward transitions in the table (worsening thermal)
    FSMState escalation = compute_escalation_target(temp);
    if (escalation > current_state_) {
        transition_to(escalation, temp);
        return;
    }

    // --- Recovery path (one step at a time, requires dwell) ---
    // Spec §9.1: upward (recovery) transitions require T_ewma < threshold AND dwell time
    if (check_recovery(temp)) {
        auto now = clock_();
        auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            now - last_transition_time_);
        auto required = dwell_time_for(current_state_);
        if (elapsed >= required) {
            FSMState target = compute_recovery_target();
            transition_to(target, temp);
        }
    }
}

FSMState MissionFSM::compute_escalation_target(double temp) const {
    // Spec §9.1 downward transition conditions (immediate):
    //   NOMINAL -> MODEL_ADAPTED: T_pred > T_warn (70)
    //   MODEL_ADAPTED -> LIGHT_MODEL: T_pred > T_action (74)
    //   LIGHT_MODEL -> RATE_REDUCED: T_actual > T_crit (77)
    //   RATE_REDUCED -> EMERGENCY: T_actual >= T_hard (80)
    //   Any -> SHUTDOWN: T_actual > T_shutdown (85)
    //
    // For escalation we use strict threshold checks and allow multi-step jumps
    // (e.g., temp=81 from NOMINAL goes directly to EMERGENCY).
    if (temp >= T_SHUTDOWN) return FSMState::SHUTDOWN;
    if (temp >= T_HARD)     return FSMState::EMERGENCY;
    if (temp >= T_CRIT)     return FSMState::RATE_REDUCED;
    if (temp >= T_ACTION)   return FSMState::LIGHT_MODEL;
    if (temp >= T_WARN)     return FSMState::MODEL_ADAPTED;
    return FSMState::NOMINAL;
}

bool MissionFSM::check_recovery(double temp) const {
    // Spec §9.1 recovery conditions — temperature must drop below a specific
    // threshold before recovery from that state is eligible:
    //   EMERGENCY -> RATE_REDUCED: T_ewma < T_crit (77) AND dwell >= 45s
    //   RATE_REDUCED -> LIGHT_MODEL: T_ewma < T_action (74) AND dwell >= 20s
    //   LIGHT_MODEL -> MODEL_ADAPTED: T_ewma < T_warn (70) AND dwell >= 10s
    //   MODEL_ADAPTED -> NOMINAL: T_ewma < T_safe (65) AND dwell >= 10s
    switch (current_state_) {
        case FSMState::EMERGENCY:      return temp < T_CRIT;
        case FSMState::RATE_REDUCED:   return temp < T_ACTION;
        case FSMState::LIGHT_MODEL:    return temp < T_WARN;
        case FSMState::MODEL_ADAPTED:  return temp < T_SAFE;
        default: return false;
    }
}

FSMState MissionFSM::compute_recovery_target() const {
    // Recovery always steps down exactly one level
    int current = static_cast<int>(current_state_);
    if (current <= 0) return FSMState::NOMINAL;
    return static_cast<FSMState>(current - 1);
}

std::chrono::seconds MissionFSM::dwell_time_for(FSMState state) const {
    // Spec §9.1 dwell times for recovery FROM each state:
    //   EMERGENCY:     45s
    //   RATE_REDUCED:  20s
    //   LIGHT_MODEL:   10s
    //   MODEL_ADAPTED: 10s
    switch (state) {
        case FSMState::EMERGENCY:      return std::chrono::seconds(45);
        case FSMState::RATE_REDUCED:   return std::chrono::seconds(20);
        case FSMState::LIGHT_MODEL:    return std::chrono::seconds(10);
        case FSMState::MODEL_ADAPTED:  return std::chrono::seconds(10);
        default:                       return std::chrono::seconds(0);
    }
}

void MissionFSM::transition_to(FSMState new_state, double temp) {
    FSMState old_state = current_state_;
    current_state_ = new_state;
    last_transition_time_ = clock_();

    logger_->log(LogLevel::warning, "MissionFSM",
                 std::string("Transition: ") + to_string(old_state) +
                 " -> " + to_string(new_state) +
                 " (Temp: " + std::to_string(temp) + "C)");

    if (event_bus_) {
        event_bus_->publish(FSMEvent{
            FSMEvent::Type::StateChanged,
            old_state,
            new_state,
            temp});
    }
}

} // namespace arise
