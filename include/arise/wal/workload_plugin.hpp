#pragma once
#include <string>
#include <vector>
#include <map>
#include <functional>
#include <any>
#include <optional>
#include <chrono>
#include <sys/types.h>
#include "arise/core/result.hpp"
#include "arise/backend/backend_interface.hpp"

namespace arise {
namespace wal {

enum class MetricType { Rate, Quality, Latency, Custom };

struct MetricDef {
    std::string name;
    MetricType type;
    std::string unit;
};

struct ResourceProfile {
    size_t expected_memory_bytes;
    size_t expected_storage_bytes;
    std::vector<std::string> compute_units; 
};

// Actions are registered by the plugin
using ActionFn = std::function<void(const std::any&)>;

class ActionRegistry {
public:
    void register_action(const std::string& name, ActionFn fn) {
        actions_[name] = std::move(fn);
    }
    void execute(const std::string& name, const std::any& arg) {
        if (actions_.count(name)) actions_[name](arg);
    }
private:
    std::map<std::string, ActionFn> actions_;
};

using TelemetrySnapshot = std::map<std::string, double>;

struct StateTransition {
    std::string target_state;
    // Evaluates telemetry (temp, power) to determine if transition should trigger
    std::function<bool(const TelemetrySnapshot&)> escalation_condition;
    
    // Recovery typically requires hysteresis (e.g. temp < threshold AND dwell time elapsed)
    // The FSM engine handles dwell time if recovery_condition returns true.
    std::function<bool(const TelemetrySnapshot&)> recovery_condition;
    int dwell_time_s = 0;
};

struct StateNode {
    std::string name;
    // Priority order matters: first matching escalation condition triggers
    std::vector<StateTransition> escalations;
    std::vector<StateTransition> recoveries;
    
    // Ordered list of action names to execute when entering this state
    std::vector<std::string> enter_actions;
};

struct StateGraph {
    std::string initial_state;
    std::map<std::string, StateNode> nodes;
};

class WorkloadPlugin {
public:
    virtual ~WorkloadPlugin() = default;

    virtual std::string plugin_name() const = 0;
    
    virtual std::vector<MetricDef> declared_metrics() const = 0;
    
    virtual StateGraph state_graph() const = 0;
    
    virtual void register_actions(ActionRegistry& registry) = 0;
    // Delivers a named adaptation (for example an FSM state name) to the plugin.
    virtual void execute_action(const std::string& /*name*/, const std::any& /*arg*/) {}
    
    // Recovery capabilities. nullopt means the plugin offers no health probe.
    virtual std::optional<bool> health_check() { return std::nullopt; }
    virtual bool supports_restart() const { return true; }

    // For a plugin running in a worker process: its pid (else -1), and a
    // deadline for whatever inference it is running.
    virtual pid_t worker_pid() const { return -1; }
    [[nodiscard]] virtual bool isolated() const { return false; }
    virtual void set_worker_spawn_hook(std::function<bool(pid_t)> /*hook*/) {}
    virtual void interrupt(std::chrono::milliseconds /*grace*/) {}

    virtual std::vector<double> run_calibration_harness(const std::string& model_id, size_t sample_count) = 0;
    
    virtual ResourceProfile resource_profile() const = 0;

    // Lifecycle extensions
    virtual bool configure(const std::string& config_json) = 0;

    // Extensibility extensions
    virtual std::vector<std::string> supported_telemetry_keys() const = 0;
    virtual std::map<std::string, std::string> default_qos_hints() const = 0;

    // Backend Factory
    virtual std::shared_ptr<arise::backend::IBackendEngine> create_backend(const std::string& backend_name) = 0;
};

} // namespace wal
} // namespace arise
