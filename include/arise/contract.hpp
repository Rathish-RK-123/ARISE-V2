#pragma once
#include "arise/predictive/settings.hpp"

#include "arise/phase1.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace arise {

// Structs mirroring spec Appendix A: arise_contract.yaml schema

struct ModelSpec {
    std::string id;
    std::string path;
    std::string backend;  // "tflite", "onnx", "openvino", "rknn"
    double quality_score;
    std::vector<int> input_shape;  // Domain-dependent, e.g. [H,W,C], [SeqLen], [Batch,SeqLen]
};

struct Constraints {
    double min_rate;
    double max_latency_p99_ms;
    double min_quality_score;
    double max_power_w;
    double max_temp_c;
};

struct ThermalThresholds {
    double t_safe;
    double t_warn;
    double t_action;
    double t_crit;
    double t_hard;
    double t_shutdown;
};

struct CalibrationConfig {
    int n_warmup;
    int n_measure;
    int thermal_test_duration_s;  // 5-minute step-load test
};

enum class DegradationAction {
    SwitchModel,
    ReduceFps,
    ReduceResolution,
    EmergencyAlert
};

struct DegradationStep {
    DegradationAction action;
};

enum class InfeasiblePolicy {
    WarnAndUseLightest,
    RefuseStart,
    DegradeGracefully
};

struct SafetyConfig {
    double hardware_trip_c;
    bool register_kernel_trip;
};

struct PolicyConfig {
    int control_interval_ms;
    int prediction_horizon_steps;
};

// Automatic fault recovery. All limits are per ACTIVE period.
struct RecoverySpec {
    bool enabled{true};
    int failure_threshold{3};        // consecutive failures before acting
    int verify_successes{5};         // consecutive successes that prove recovery
    int verify_timeout_s{60};
    int max_backend_restarts{2};
    int max_workload_restarts{1};
    int max_activation_retries{2};
    int backoff_initial_ms{1000};    // doubles per restart
    int backoff_max_ms{30000};
    int max_episodes{3};             // recoveries within the window before giving up
    int episode_window_s{600};
    int inference_timeout_ms{30000};
};

struct QoSContract {
    std::string mission;
    std::string version;
    std::string workload_type;
    // Defaults to passive arming. Only an explicit activation may acquire a
    // workload device, load model weights, calibrate, or execute inference.
    bool autostart{false};
    // `plugin_isolation: process` runs the plugin in a worker process.
    bool isolate_plugin{false};
    Constraints constraints;
    std::vector<std::string> priority_order;
    std::vector<std::string> model_degradation_order;
    std::vector<ModelSpec> models;
    std::vector<DegradationStep> degradation_steps;
    ThermalThresholds thermal_thresholds;
    CalibrationConfig calibration;
    PolicyConfig policy;
    SafetyConfig safety;
    InfeasiblePolicy infeasible_policy;
    RecoverySpec recovery;
    predictive::PredictiveSpec predictive;
};

class ContractParser {
public:
    // Parse and validate arise.yaml from the given path.
    // Returns a fully validated QoSContract or throws arise::Error
    // naming the exact field that failed validation.
    static QoSContract parse(const std::string& yaml_path);

    // Validate an already-parsed contract for semantic correctness.
    // Checks: model files exist, thresholds are physically sane, etc.
    static void validate(const QoSContract& contract);
};

} // namespace arise
