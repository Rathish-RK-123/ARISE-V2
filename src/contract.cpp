#include "arise/contract.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <yaml-cpp/yaml.h>

namespace arise {

namespace {

void require_field(const YAML::Node& node, const std::string& field,
                   const std::string& context) {
    if (!node[field] || node[field].IsNull()) {
        throw Error(ErrorCode::parse_failure,
                    "Missing required field: " + context + "." + field);
    }
}

template <typename T>
T get_field(const YAML::Node& node, const std::string& field,
            const std::string& context) {
    require_field(node, field, context);
    try {
        return node[field].as<T>();
    } catch (const YAML::Exception& e) {
        throw Error(ErrorCode::parse_failure,
                    "Invalid type for field " + context + "." + field +
                    ": " + e.what());
    }
}

template <typename T>
T get_field_or(const YAML::Node& node, const std::string& field, T default_val) {
    if (!node[field] || node[field].IsNull()) {
        return default_val;
    }
    try {
        return node[field].as<T>();
    } catch (const YAML::Exception&) {
        return default_val;
    }
}

DegradationAction parse_action(const std::string& action_str,
                                const std::string& context) {
    if (action_str == "switch_model") return DegradationAction::SwitchModel;
    if (action_str == "reduce_fps") return DegradationAction::ReduceFps;
    if (action_str == "reduce_resolution") return DegradationAction::ReduceResolution;
    if (action_str == "emergency_alert") return DegradationAction::EmergencyAlert;
    throw Error(ErrorCode::parse_failure,
                "Unknown degradation action '" + action_str + "' in " + context);
}

InfeasiblePolicy parse_infeasible_policy(const std::string& policy_str) {
    if (policy_str == "warn_and_use_lightest") return InfeasiblePolicy::WarnAndUseLightest;
    if (policy_str == "refuse_start") return InfeasiblePolicy::RefuseStart;
    if (policy_str == "degrade_gracefully") return InfeasiblePolicy::DegradeGracefully;
    throw Error(ErrorCode::parse_failure,
                "Unknown contract_infeasible_policy: '" + policy_str + "'");
}

} // anonymous namespace

QoSContract ContractParser::parse(const std::string& yaml_path, const ModelFileCheck model_files) {
    if (!std::filesystem::exists(yaml_path)) {
        throw Error(ErrorCode::io_failure,
                    "Contract file not found: " + yaml_path);
    }

    YAML::Node root;
    try {
        root = YAML::LoadFile(yaml_path);
    } catch (const YAML::Exception& e) {
        throw Error(ErrorCode::parse_failure,
                    "Failed to parse YAML: " + std::string(e.what()));
    }

    require_field(root, "arise_contract", "root");
    auto contract_node = root["arise_contract"];

    QoSContract contract;

    // Metadata
    contract.mission = get_field<std::string>(contract_node, "mission", "arise_contract");
    contract.version = get_field<std::string>(contract_node, "version", "arise_contract");
    contract.workload_type = get_field_or<std::string>(contract_node, "workload_type", "cv");
    contract.autostart = get_field_or<bool>(contract_node, "autostart", false);
    const auto isolation = get_field_or<std::string>(contract_node, "plugin_isolation", "in_process");
    if (isolation != "in_process" && isolation != "process") {
        throw Error(ErrorCode::parse_failure, "arise_contract.plugin_isolation must be 'in_process' or 'process'");
    }
    contract.isolate_plugin = isolation == "process";

    // Constraints
    require_field(contract_node, "constraints", "arise_contract");
    auto cnode = contract_node["constraints"];
    contract.constraints.min_rate = get_field<double>(cnode, "min_rate", "constraints");
    contract.constraints.max_latency_p99_ms = get_field<double>(cnode, "max_latency_p99_ms", "constraints");
    contract.constraints.min_quality_score = get_field<double>(cnode, "min_quality_score", "constraints");
    contract.constraints.max_power_w = get_field<double>(cnode, "max_power_w", "constraints");
    contract.constraints.max_temp_c = get_field<double>(cnode, "max_temp_c", "constraints");

    // Priority order
    require_field(contract_node, "priority_order", "arise_contract");
    auto pnode = contract_node["priority_order"];
    if (!pnode.IsSequence() || pnode.size() == 0) {
        throw Error(ErrorCode::parse_failure,
                    "arise_contract.priority_order must be a non-empty list");
    }
    for (const auto& item : pnode) {
        contract.priority_order.push_back(item.as<std::string>());
    }

    // Model degradation order
    if (contract_node["model_degradation_order"]) {
        auto dnode = contract_node["model_degradation_order"];
        if (!dnode.IsSequence() || dnode.size() == 0) {
            throw Error(ErrorCode::parse_failure,
                        "arise_contract.model_degradation_order must be a non-empty list");
        }
        for (const auto& item : dnode) {
            contract.model_degradation_order.push_back(item.as<std::string>());
        }
    }

    // Models
    require_field(contract_node, "models", "arise_contract");
    auto mnode = contract_node["models"];
    if (!mnode.IsSequence() || mnode.size() == 0) {
        throw Error(ErrorCode::parse_failure,
                    "arise_contract.models must be a non-empty list");
    }
    for (std::size_t i = 0; i < mnode.size(); ++i) {
        auto mn = mnode[i];
        std::string ctx = "models[" + std::to_string(i) + "]";
        ModelSpec model;
        model.id = get_field<std::string>(mn, "id", ctx);
        model.path = get_field<std::string>(mn, "path", ctx);
        if (!std::filesystem::exists(model.path) && std::filesystem::path(model.path).is_relative()) {
            auto parent = std::filesystem::path(yaml_path).parent_path();
            if (!parent.empty() && std::filesystem::exists(parent / model.path)) {
                model.path = (parent / model.path).string();
            }
        }
        model.backend = get_field_or<std::string>(mn, "backend", "tflite");
        model.quality_score = get_field<double>(mn, "quality_score", ctx);

        require_field(mn, "input_shape", ctx);
        auto shape = mn["input_shape"];
        if (!shape.IsSequence() || shape.size() == 0) {
            throw Error(ErrorCode::parse_failure,
                        ctx + ".input_shape must be a non-empty list of integers");
        }
        for (const auto& dim : shape) {
            model.input_shape.push_back(dim.as<int>());
        }

        contract.models.push_back(std::move(model));
    }

    // Degradation steps
    require_field(contract_node, "degradation_steps", "arise_contract");
    auto dnode = contract_node["degradation_steps"];
    if (!dnode.IsSequence() || dnode.size() == 0) {
        throw Error(ErrorCode::parse_failure,
                    "arise_contract.degradation_steps must be a non-empty list");
    }
    for (std::size_t i = 0; i < dnode.size(); ++i) {
        std::string ctx = "degradation_steps[" + std::to_string(i) + "]";
        auto action_str = get_field<std::string>(dnode[i], "action", ctx);
        contract.degradation_steps.push_back({parse_action(action_str, ctx)});
    }

    // Thermal thresholds (with defaults from spec §9.1)
    if (contract_node["thermal_thresholds"]) {
        auto tnode = contract_node["thermal_thresholds"];
        contract.thermal_thresholds.t_safe = get_field_or<double>(tnode, "t_safe", 65.0);
        contract.thermal_thresholds.t_warn = get_field_or<double>(tnode, "t_warn", 70.0);
        contract.thermal_thresholds.t_action = get_field_or<double>(tnode, "t_action", 74.0);
        contract.thermal_thresholds.t_crit = get_field_or<double>(tnode, "t_crit", 77.0);
        contract.thermal_thresholds.t_hard = get_field_or<double>(tnode, "t_hard", 80.0);
        contract.thermal_thresholds.t_shutdown = get_field_or<double>(tnode, "t_shutdown", 85.0);
    } else {
        contract.thermal_thresholds = {65.0, 70.0, 74.0, 77.0, 80.0, 85.0};
    }

    // Calibration config (with defaults from spec §5.1.2)
    if (contract_node["calibration"]) {
        auto calnode = contract_node["calibration"];
        contract.calibration.n_warmup = get_field_or<int>(calnode, "n_warmup", 10);
        contract.calibration.n_measure = get_field_or<int>(calnode, "n_measure", 100);
        contract.calibration.thermal_test_duration_s = get_field_or<int>(calnode, "thermal_test_duration_s", 300);
    } else {
        contract.calibration = {10, 100, 300};
    }

    // Policy config
    if (contract_node["policy"]) {
        auto polnode = contract_node["policy"];
        contract.policy.control_interval_ms = get_field_or<int>(polnode, "control_interval_ms", 200);
        contract.policy.prediction_horizon_steps = get_field_or<int>(polnode, "prediction_horizon_steps", 25);
    } else {
        contract.policy = {200, 25};
    }

    // Safety config
    if (contract_node["safety"]) {
        auto snode = contract_node["safety"];
        contract.safety.hardware_trip_c = get_field_or<double>(snode, "hardware_trip_c", 85.0);
        contract.safety.register_kernel_trip = get_field_or<bool>(snode, "register_kernel_trip", true);
    } else {
        contract.safety = {85.0, true};
    }

    // Fault recovery (all optional)
    if (const auto rnode = contract_node["recovery"]) {
        auto& r = contract.recovery;
        r.enabled = get_field_or<bool>(rnode, "enabled", r.enabled);
        const auto bounded = [&rnode](const char* key, int& value, int low, int high) {
            value = get_field_or<int>(rnode, key, value);
            if (value < low || value > high) {
                throw Error(ErrorCode::parse_failure, std::string("arise_contract.recovery.") + key +
                            " must be between " + std::to_string(low) + " and " + std::to_string(high));
            }
        };
        bounded("failure_threshold", r.failure_threshold, 1, 100);
        bounded("verify_successes", r.verify_successes, 1, 1000);
        bounded("verify_timeout_s", r.verify_timeout_s, 1, 3600);
        bounded("max_backend_restarts", r.max_backend_restarts, 0, 10);
        bounded("max_workload_restarts", r.max_workload_restarts, 0, 10);
        bounded("max_activation_retries", r.max_activation_retries, 0, 10);
        bounded("backoff_initial_ms", r.backoff_initial_ms, 10, 60000);
        bounded("backoff_max_ms", r.backoff_max_ms, 10, 600000);
        bounded("max_episodes", r.max_episodes, 1, 100);
        bounded("episode_window_s", r.episode_window_s, 1, 86400);
        bounded("inference_timeout_ms", r.inference_timeout_ms, 100, 600000);
    }

    // Predictive resource management (all optional, off by default)
    if (const auto pnode = contract_node["predictive"]) {
        auto& p = contract.predictive;
        p.enabled = get_field_or<bool>(pnode, "enabled", p.enabled);
        p.adapt = get_field_or<bool>(pnode, "adapt", p.adapt);
        p.critical = get_field_or<bool>(pnode, "critical", p.critical);
        const auto bounded = [&pnode](const char* key, auto& value, const double low, const double high) {
            value = get_field_or<std::remove_reference_t<decltype(value)>>(pnode, key, value);
            if (!(value >= low && value <= high)) {
                throw Error(ErrorCode::parse_failure, std::string("arise_contract.predictive.") + key +
                            " must be between " + std::to_string(low) + " and " + std::to_string(high));
            }
        };
        bounded("sample_ms", p.sample_ms, 100, 10000);
        bounded("horizon_s", p.horizon_s, 1, 300);
        bounded("min_samples", p.min_samples, 3, 600);
        bounded("consecutive", p.consecutive, 1, 100);
        bounded("clear_s", p.clear_s, 1, 3600);
        bounded("cpu_high_pct", p.cpu_high_pct, 1, 100);
        bounded("cpu_external_pct", p.cpu_external_pct, 0, 100);
        bounded("mem_available_min_mb", p.mem_available_min_mb, 0, 1048576);
        bounded("temp_high_c", p.temp_high_c, 1, 120);
        bounded("latency_factor", p.latency_factor, 1, 100);
        bounded("min_rate_hz", p.min_rate_hz, 0.001, 100);
    }

    // Contract infeasible policy
    auto infeasible_str = get_field_or<std::string>(
        contract_node, "contract_infeasible_policy", "warn_and_use_lightest");
    contract.infeasible_policy = parse_infeasible_policy(infeasible_str);

    // Derive model_degradation_order if missing
    if (contract.model_degradation_order.empty()) {
        for (const auto& model : contract.models) {
            contract.model_degradation_order.push_back(model.id);
        }
    }

    // Run semantic validation
    validate(contract, model_files);
    if (model_files == ModelFileCheck::deferred) {
        for (const auto& model : contract.models) {
            if (!std::filesystem::exists(model.path)) contract.missing_models.push_back(model.id + ": " + model.path);
        }
    }

    return contract;
}

void ContractParser::validate(const QoSContract& contract, const ModelFileCheck model_files) {
    // Validate thermal threshold ordering: T_safe < T_warn < T_action < T_crit < T_hard < T_shutdown
    const auto& t = contract.thermal_thresholds;
    if (!(t.t_safe < t.t_warn)) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: t_safe (" + std::to_string(t.t_safe) +
                    ") must be < t_warn (" + std::to_string(t.t_warn) + ")");
    }
    if (!(t.t_warn < t.t_action)) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: t_warn (" + std::to_string(t.t_warn) +
                    ") must be < t_action (" + std::to_string(t.t_action) + ")");
    }
    if (!(t.t_action < t.t_crit)) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: t_action (" + std::to_string(t.t_action) +
                    ") must be < t_crit (" + std::to_string(t.t_crit) + ")");
    }
    if (!(t.t_crit < t.t_hard)) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: t_crit (" + std::to_string(t.t_crit) +
                    ") must be < t_hard (" + std::to_string(t.t_hard) + ")");
    }
    if (!(t.t_hard < t.t_shutdown)) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: t_hard (" + std::to_string(t.t_hard) +
                    ") must be < t_shutdown (" + std::to_string(t.t_shutdown) + ")");
    }

    // Validate physical sanity of thresholds
    if (t.t_safe < 0.0 || t.t_shutdown > 150.0) {
        throw Error(ErrorCode::parse_failure,
                    "thermal_thresholds: values outside physically sane range (0-150C)");
    }

    // Validate constraints
    if (contract.constraints.min_rate <= 0.0) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.min_rate must be positive");
    }
    if (contract.constraints.max_latency_p99_ms <= 0.0) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.max_latency_p99_ms must be positive");
    }
    if (contract.constraints.min_quality_score < 0.0 || contract.constraints.min_quality_score > 1.0) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.min_quality_score must be in [0.0, 1.0]");
    }
    if (contract.constraints.max_power_w <= 0.0) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.max_power_w must be positive");
    }
    if (contract.constraints.max_temp_c <= 0.0) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.max_temp_c must be positive");
    }
    if (contract.constraints.max_temp_c >= t.t_hard) {
        throw Error(ErrorCode::parse_failure,
                    "constraints.max_temp_c (" + std::to_string(contract.constraints.max_temp_c) +
                    ") must be below thermal_thresholds.t_hard (" + std::to_string(t.t_hard) + ")");
    }

    if (contract.model_degradation_order.size() != contract.models.size()) {
        throw Error(ErrorCode::parse_failure,
                    "model_degradation_order size must match models size");
    }
    for (const auto& id : contract.model_degradation_order) {
        bool found = false;
        for (const auto& m : contract.models) {
            if (m.id == id) {
                found = true;
                break;
            }
        }
        if (!found) {
            throw Error(ErrorCode::parse_failure,
                        "model_degradation_order contains unknown model id: " + id);
        }
    }

    // Validate models: check that each model file exists
    for (const auto& model : contract.models) {
        if (model.id.empty()) {
            throw Error(ErrorCode::parse_failure,
                        "models[]: model id must not be empty");
        }
        if (model_files == ModelFileCheck::strict && !std::filesystem::exists(model.path)) {
            throw Error(ErrorCode::parse_failure,
                        "models[" + model.id + "].path: file not found: " + model.path);
        }
        if (model.quality_score < 0.0 || model.quality_score > 1.0) {
            throw Error(ErrorCode::parse_failure,
                        "models[" + model.id + "].quality_score must be in [0.0, 1.0]");
        }
        if (model.input_shape.empty()) {
            throw Error(ErrorCode::parse_failure,
                        "models[" + model.id + "].input_shape must not be empty");
        }
        for (int dim : model.input_shape) {
            if (dim <= 0) {
                throw Error(ErrorCode::parse_failure,
                            "models[" + model.id + "].input_shape dimensions must be positive");
            }
        }
    }

    // Validate that at least one model meets accuracy floor
    bool any_meets_accuracy = false;
    for (const auto& model : contract.models) {
        if (model.quality_score >= contract.constraints.min_quality_score) {
            any_meets_accuracy = true;
            break;
        }
    }
    if (!any_meets_accuracy) {
        throw Error(ErrorCode::parse_failure,
                    "No model meets constraints.min_quality_score (" +
                    std::to_string(contract.constraints.min_quality_score) +
                    "). Check model accuracy values.");
    }
}

} // namespace arise

namespace arise {
void ContractParser::require_models_present(const QoSContract& contract) {
    std::string missing;
    for (const auto& model : contract.models) {
        if (!std::filesystem::exists(model.path)) {
            missing += (missing.empty() ? "" : "; ") + ("models[" + model.id + "].path: file not found: " + model.path);
        }
    }
    if (!missing.empty()) throw Error(ErrorCode::not_found, "Cannot activate workload, model file missing: " + missing);
}
} // namespace arise
