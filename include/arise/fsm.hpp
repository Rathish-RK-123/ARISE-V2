#pragma once

#include "arise/phase1.hpp"
#include "arise/wal/workload_plugin.hpp"
#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace arise {

// Legacy wrapper to keep 61 CV tests compiling while using generic string states.
struct FSMState {
    std::string val;
    FSMState() : val("NOMINAL") {}
    FSMState(const char* s) : val(s) {}
    FSMState(const std::string& s) : val(s) {}
    
    operator std::string() const { return val; }
    bool operator==(const FSMState& o) const { return val == o.val; }
    bool operator!=(const FSMState& o) const { return val != o.val; }
    bool operator<(const FSMState& o) const { return val < o.val; }
    bool operator>(const FSMState& o) const { return val > o.val; }

    static const FSMState NOMINAL;
    static const FSMState MODEL_ADAPTED;
    static const FSMState LIGHT_MODEL;
    static const FSMState RATE_REDUCED;
    static const FSMState EMERGENCY;
    static const FSMState SHUTDOWN;
};

inline const FSMState FSMState::NOMINAL = "NOMINAL";
inline const FSMState FSMState::MODEL_ADAPTED = "MODEL_ADAPTED";
inline const FSMState FSMState::LIGHT_MODEL = "LIGHT_MODEL";
inline const FSMState FSMState::RATE_REDUCED = "RATE_REDUCED";
inline const FSMState FSMState::EMERGENCY = "EMERGENCY";
inline const FSMState FSMState::SHUTDOWN = "SHUTDOWN";

inline const std::string& to_string(const FSMState& state) noexcept {
    return state.val;
}

struct FSMEvent {
    enum class Type { StateChanged };
    Type type;
    FSMState old_state;
    FSMState new_state;
    double current_temperature;
};

using ClockFn = std::function<std::chrono::steady_clock::time_point()>;

class MissionFSM {
public:
    MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
               std::shared_ptr<Logger> logger,
               wal::StateGraph graph);

    MissionFSM(std::shared_ptr<EventBus<FSMEvent>> event_bus,
               std::shared_ptr<Logger> logger,
               ClockFn clock,
               wal::StateGraph graph);

    void update_telemetry(const wal::TelemetrySnapshot& snap);
    void update_temperature(double temp_celsius, double power_w = 0.0) {
        update_telemetry({{"temp_cpu", temp_celsius}, {"power_total", power_w}});
    }

    [[nodiscard]] FSMState current_state() const noexcept { return current_state_; }

private:
    void transition_to(const std::string& new_state, const wal::TelemetrySnapshot& snap);

    std::shared_ptr<EventBus<FSMEvent>> event_bus_;
    std::shared_ptr<Logger> logger_;
    ClockFn clock_;
    
    wal::StateGraph graph_;

    FSMState current_state_{"NOMINAL"};
    std::chrono::steady_clock::time_point last_transition_time_;
};

} // namespace arise
