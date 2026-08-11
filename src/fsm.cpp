#include "arise/fsm.hpp"

namespace arise {

MissionFSM::MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
                       std::shared_ptr<Logger> logger,
                       wal::StateGraph graph)
    : MissionFSM(std::move(event_bus), std::move(logger),
                 []() { return std::chrono::steady_clock::now(); },
                 std::move(graph)) {}

MissionFSM::MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
                       std::shared_ptr<Logger> logger,
                       ClockFn clock,
                       wal::StateGraph graph)
    : event_bus_(std::move(event_bus)),
      logger_(std::move(logger)),
      clock_(std::move(clock)),
      graph_(std::move(graph)),
      last_transition_time_(clock_()) {
    
    current_state_ = FSMState(graph_.initial_state);
}

void MissionFSM::update_telemetry(const wal::TelemetrySnapshot& snap) {
    if (graph_.nodes.empty()) return; // No graph loaded
    if (graph_.nodes.find(current_state_.val) == graph_.nodes.end()) return; // Invalid state

    const auto& node = graph_.nodes.at(current_state_.val);

    // Terminal check - if no transitions out, do not evaluate
    if (node.escalations.empty() && node.recoveries.empty()) return;

    // Evaluate Escalations first
    for (const auto& esc : node.escalations) {
        if (esc.escalation_condition && esc.escalation_condition(snap)) {
            transition_to(esc.target_state, snap);
            return; // Only take highest priority valid transition
        }
    }

    // Evaluate Recoveries
    auto now = clock_();
    auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(now - last_transition_time_).count();

    for (const auto& rec : node.recoveries) {
        if (rec.recovery_condition && rec.recovery_condition(snap)) {
            if (elapsed >= rec.dwell_time_s) {
                transition_to(rec.target_state, snap);
                return;
            }
        }
    }
}

void MissionFSM::transition_to(const std::string& new_state, const wal::TelemetrySnapshot& snap) {
    FSMState old_state = current_state_;
    current_state_ = FSMState(new_state);
    last_transition_time_ = clock_();

    std::string detail;
    if (snap.count("temp_cpu")) {
        detail = " (Temp: " + std::to_string(snap.at("temp_cpu")) + "C)";
    } else if (!snap.empty()) {
        detail = " (";
        bool first = true;
        for (const auto& [k, v] : snap) {
            if (!first) detail += ", ";
            detail += k + ": " + std::to_string(v);
            first = false;
        }
        detail += ")";
    }

    logger_->log(LogLevel::warning, "MissionFSM",
                 std::string("Transition: ") + old_state.val +
                 " -> " + new_state + detail);

    double temp_val = snap.count("temp_cpu") ? snap.at("temp_cpu") : 0.0;
    if (event_bus_) {
        event_bus_->publish(FSMEvent{
            FSMEvent::Type::StateChanged,
            old_state,
            current_state_,
            temp_val});
    }
}

} // namespace arise
