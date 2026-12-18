#pragma once

// Fault model shared by detection, correlation, policy and recovery.

#include <cstdint>
#include <string>
#include <vector>

namespace arise::diagnostics {

enum class FaultCategory { Hardware, Thermal, Memory, Cpu, Inference, Plugin, Resource, Lifecycle, Backend, Unknown };
enum class Severity { Warning, Recoverable, Critical, Unknown };
enum class Resolution { Observed, Recovering, Resolved, Unresolved };

enum class FaultCode {
    InferenceFailure,
    InferenceTimeout,
    BackendFailure,
    ExecutionStalled,
    InputUnavailable,
    PluginExecution,
    PluginHealth,
    ActivationFailure,
    ReleaseFailure,
    AllocationFailure,
    ResourceControlFailure,
    MemoryPressure,
    CpuPressure,
    ThermalLimit,
    ThermalSensor,
    UnderVoltage,
    Unknown,
};

struct FaultTraits {
    const char* name;
    FaultCategory category;
    Severity severity;
    bool recoverable;  // eligible for an automatic recovery action
};

[[nodiscard]] constexpr FaultTraits traits(const FaultCode code) noexcept {
    switch (code) {
        case FaultCode::InferenceFailure: return {"INFERENCE_FAILURE", FaultCategory::Inference, Severity::Recoverable, true};
        case FaultCode::InferenceTimeout: return {"INFERENCE_TIMEOUT", FaultCategory::Inference, Severity::Recoverable, true};
        case FaultCode::BackendFailure: return {"BACKEND_FAILURE", FaultCategory::Backend, Severity::Recoverable, true};
        case FaultCode::ExecutionStalled: return {"EXECUTION_STALLED", FaultCategory::Cpu, Severity::Critical, false};
        case FaultCode::InputUnavailable: return {"INPUT_UNAVAILABLE", FaultCategory::Plugin, Severity::Recoverable, true};
        case FaultCode::PluginExecution: return {"PLUGIN_EXECUTION", FaultCategory::Plugin, Severity::Recoverable, true};
        case FaultCode::PluginHealth: return {"PLUGIN_UNHEALTHY", FaultCategory::Plugin, Severity::Recoverable, true};
        case FaultCode::ActivationFailure: return {"ACTIVATION_FAILURE", FaultCategory::Lifecycle, Severity::Recoverable, true};
        case FaultCode::ReleaseFailure: return {"RELEASE_FAILURE", FaultCategory::Lifecycle, Severity::Critical, false};
        case FaultCode::AllocationFailure: return {"ALLOCATION_FAILURE", FaultCategory::Memory, Severity::Recoverable, true};
        case FaultCode::ResourceControlFailure: return {"RESOURCE_CONTROL_FAILURE", FaultCategory::Resource, Severity::Critical, false};
        case FaultCode::MemoryPressure: return {"MEMORY_PRESSURE", FaultCategory::Memory, Severity::Warning, false};
        case FaultCode::CpuPressure: return {"CPU_PRESSURE", FaultCategory::Cpu, Severity::Warning, false};
        case FaultCode::ThermalLimit: return {"THERMAL_LIMIT", FaultCategory::Thermal, Severity::Warning, false};
        case FaultCode::ThermalSensor: return {"THERMAL_SENSOR", FaultCategory::Hardware, Severity::Critical, false};
        case FaultCode::UnderVoltage: return {"UNDER_VOLTAGE", FaultCategory::Hardware, Severity::Warning, false};
        case FaultCode::Unknown: break;
    }
    return {"UNKNOWN", FaultCategory::Unknown, Severity::Unknown, false};
}

[[nodiscard]] constexpr const char* to_string(const FaultCategory c) noexcept {
    constexpr const char* names[] = {"HARDWARE", "THERMAL", "MEMORY", "CPU", "INFERENCE",
                                     "PLUGIN", "RESOURCE", "LIFECYCLE", "BACKEND", "UNKNOWN"};
    return names[static_cast<int>(c)];
}
[[nodiscard]] constexpr const char* to_string(const Severity s) noexcept {
    constexpr const char* names[] = {"WARNING", "RECOVERABLE", "CRITICAL", "UNKNOWN"};
    return names[static_cast<int>(s)];
}
[[nodiscard]] constexpr const char* to_string(const Resolution r) noexcept {
    constexpr const char* names[] = {"OBSERVED", "RECOVERING", "RESOLVED", "UNRESOLVED"};
    return names[static_cast<int>(r)];
}

struct Diagnosis {
    std::string probable_cause{"unknown: no correlated evidence"};
    std::vector<std::string> supporting;  // independent signals seen recently
    // Documented method: the number of independent supporting signals.
    // 0 = "none", 1 = "low", 2 or more = "medium". Never "certain".
    std::string confidence{"none"};
};

struct Fault {
    std::uint64_t id{0};
    FaultCode code{FaultCode::Unknown};
    std::string workload;
    std::string subsystem;
    std::vector<std::string> evidence;  // raw, as observed
    std::int64_t first_seen_ms{0};
    std::int64_t last_seen_ms{0};
    std::uint64_t occurrences{0};
    Resolution resolution{Resolution::Observed};
    Diagnosis diagnosis;
};

} // namespace arise::diagnostics
