#pragma once

// Inputs and outputs of PolicyEngine::select_recovery().

#include "arise/diagnostics/fault.hpp"

namespace arise::diagnostics {

// Ordered from least to most disruptive.
enum class RecoveryAction { Observe, Adapt, RestartBackend, RestartWorkload, Degrade, Defer };

[[nodiscard]] constexpr const char* to_string(const RecoveryAction a) noexcept {
    constexpr const char* names[] = {"observe", "reduce_rate", "restart_backend", "restart_workload",
                                     "safe_degraded", "defer"};
    return names[static_cast<int>(a)];
}

struct RecoveryContext {
    FaultCode code{FaultCode::Unknown};
    bool can_restart_backend{false};
    bool can_restart_workload{false};
    bool thermal_critical{false};  // EMERGENCY or SHUTDOWN: add no load
    int adaptations{0};
    int backend_restarts{0};
    int workload_restarts{0};
    int episodes{1};  // recovery episodes within the window, including this one
};

} // namespace arise::diagnostics
