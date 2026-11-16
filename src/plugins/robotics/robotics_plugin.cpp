#include "arise/wal/plugin_abi.h"
#include "arise/wal/input_provider_utils.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr double kNominalNodeRateHz = 100.0;
constexpr double kNominalSensorRateHz = 100.0;
constexpr int kNominalQosDepth = 10;
constexpr int kDegradedQosDepth = 2;
constexpr size_t kHintCount = 6;

ARISEPluginManifest g_manifest = {
    "Robotics Workload Abstraction Plugin",
    "51c4f5f2-3a4b-4f11-98cd-26565e225181",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "RoboticsWorkloadAbstraction",
    "None",
    "Metrics,StateGraph,GenericWorkloadActions,NoROS2Integration,WorkloadInput",
    "6.0",
    "ARISE Team"
};

char* duplicate_string(const std::string& value) {
    auto* result = static_cast<char*>(std::malloc(value.size() + 1));
    if (result == nullptr) return nullptr;
    std::memcpy(result, value.c_str(), value.size() + 1);
    return result;
}

void free_graph(CStateGraph* graph) {
    if (graph == nullptr) return;
    for (size_t index = 0; index < graph->num_nodes; ++index) {
        delete[] graph->nodes[index].escalations;
        delete[] graph->nodes[index].recoveries;
    }
    delete[] graph->nodes;
    delete graph;
}

} // namespace

// This is deliberately a representation of a robotics workload, not a ROS 2
// client.  Every mutable value below is local declarative state which an
// eventual ROS/DDS integration may consume.  No node, topic, DDS queue, or
// hardware device is created or controlled by this Phase-2 plugin.
struct ARISEPluginHandle {
    std::mutex mutex;
    bool initialized{false};
    double node_execution_rate_hz{kNominalNodeRateHz};
    int sensor_subsample_factor{1};
    bool qos_reliable{true};
    int qos_depth{kNominalQosDepth};
    std::string state_path;
};

namespace {

struct ProfileSnapshot {
    double node_execution_rate_hz;
    double sensor_update_rate_hz;
    int sensor_subsample_factor;
    bool qos_reliable;
    int qos_depth;
};

ProfileSnapshot snapshot(const ARISEPluginHandle& plugin) {
    return {
        plugin.node_execution_rate_hz,
        kNominalSensorRateHz / static_cast<double>(plugin.sensor_subsample_factor),
        plugin.sensor_subsample_factor,
        plugin.qos_reliable,
        plugin.qos_depth,
    };
}

CQoSHint* make_hints(const ProfileSnapshot& state) {
    auto* hints = static_cast<CQoSHint*>(std::calloc(kHintCount + 1, sizeof(CQoSHint)));
    if (hints == nullptr) return nullptr;
    const std::string values[kHintCount] = {
        std::to_string(state.node_execution_rate_hz),
        std::to_string(state.sensor_update_rate_hz),
        std::to_string(state.sensor_subsample_factor),
        state.qos_reliable ? "reliable" : "best_effort",
        std::to_string(state.qos_depth),
        "not_implemented",
    };
    const char* keys[kHintCount] = {
        "node_execution_rate_hz",
        "sensor_update_rate_hz",
        "sensor_subsample_factor",
        "qos_reliability",
        "qos_depth",
        "ros2_integration",
    };
    for (size_t index = 0; index < kHintCount; ++index) {
        hints[index].key = duplicate_string(keys[index]);
        hints[index].value = duplicate_string(values[index]);
        if (hints[index].key == nullptr || hints[index].value == nullptr) {
            for (size_t allocated = 0; allocated <= index; ++allocated) {
                std::free(const_cast<char*>(hints[allocated].key));
                std::free(const_cast<char*>(hints[allocated].value));
            }
            std::free(hints);
            return nullptr;
        }
    }
    return hints;
}

bool temperature_at_least(const CTelemetryMetric* metrics, size_t count, double threshold) {
    if (metrics == nullptr) return false;
    for (size_t index = 0; index < count; ++index) {
        if (metrics[index].key != nullptr && std::strcmp(metrics[index].key, "temp_cpu") == 0) {
            return metrics[index].value >= threshold;
        }
    }
    return false;
}

bool temperature_below(const CTelemetryMetric* metrics, size_t count, double threshold) {
    if (metrics == nullptr) return false;
    for (size_t index = 0; index < count; ++index) {
        if (metrics[index].key != nullptr && std::strcmp(metrics[index].key, "temp_cpu") == 0) {
            return metrics[index].value < threshold;
        }
    }
    return false;
}

} // namespace

extern "C" {

const ARISEPluginManifest* arise_plugin_manifest(void) { return &g_manifest; }

ARISEPluginHandle* arise_plugin_create(void) { return new ARISEPluginHandle(); }

void arise_plugin_destroy(ARISEPluginHandle* plugin) { delete plugin; }

int arise_plugin_initialize(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return -1;
    std::lock_guard<std::mutex> lock(plugin->mutex);
    plugin->initialized = true;
    return 0;
}

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) {
    if (plugin == nullptr) return -1;
    // This validates a caller-supplied recorded state snapshot. It does not
    // claim a ROS 2 or live-robot transport implementation.
    const auto source = arise::wal::input_detail::configured_existing_file(
        config_json, "state_path", "ARISE_ROBOTICS_STATE_PATH",
        {"/var/lib/arise/data/rl_go1_velocity_states.csv",
         "./tests/fixtures/rl_go1_velocity_states.csv", "../tests/fixtures/rl_go1_velocity_states.csv"});
    if (!source) return -1;
    std::lock_guard<std::mutex> lock(plugin->mutex);
    plugin->state_path = *source;
    return 0;
}

int arise_plugin_start(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    if (plugin == nullptr || out_metrics == nullptr) return 0;
    *out_metrics = new CMetricDef[5]{
        {"robotics_node_execution_rate_hz", 0, "Hz"},
        {"robotics_sensor_update_rate_hz", 0, "Hz"},
        {"robotics_sensor_subsample_factor", 3, "ratio"},
        {"robotics_qos_reliability", 3, "enum"},
        {"robotics_qos_depth", 3, "messages"},
    };
    return 5;
}

void arise_plugin_free_metrics(CMetricDef* metrics) { delete[] metrics; }

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return nullptr;
    auto* graph = new CStateGraph{};
    graph->initial_state = "NOMINAL";
    graph->num_nodes = 4;
    graph->nodes = new CStateNode[graph->num_nodes]{};
    const auto make_node = [](CStateNode& node, const char* name, size_t escalations, size_t recoveries) {
        node.name = name;
        node.num_escalations = escalations;
        node.escalations = escalations == 0 ? nullptr : new CStateTransition[escalations];
        node.num_recoveries = recoveries;
        node.recoveries = recoveries == 0 ? nullptr : new CStateTransition[recoveries];
    };
    make_node(graph->nodes[0], "NOMINAL", 3, 0);
    graph->nodes[0].escalations[0] = {"REDUCE_NODE_RATE", 0};
    graph->nodes[0].escalations[1] = {"SUBSAMPLE_SENSOR_TOPICS", 0};
    graph->nodes[0].escalations[2] = {"LOWER_QOS_RELIABILITY_DEPTH", 0};
    make_node(graph->nodes[1], "REDUCE_NODE_RATE", 2, 1);
    graph->nodes[1].escalations[0] = {"SUBSAMPLE_SENSOR_TOPICS", 0};
    graph->nodes[1].escalations[1] = {"LOWER_QOS_RELIABILITY_DEPTH", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};
    make_node(graph->nodes[2], "SUBSAMPLE_SENSOR_TOPICS", 1, 1);
    graph->nodes[2].escalations[0] = {"LOWER_QOS_RELIABILITY_DEPTH", 0};
    graph->nodes[2].recoveries[0] = {"REDUCE_NODE_RATE", 10};
    make_node(graph->nodes[3], "LOWER_QOS_RELIABILITY_DEPTH", 0, 1);
    graph->nodes[3].recoveries[0] = {"SUBSAMPLE_SENSOR_TOPICS", 10};
    return graph;
}

void arise_plugin_free_graph(CStateGraph* graph) { free_graph(graph); }

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target,
                                  const CTelemetryMetric* metrics, size_t num_metrics) {
    (void)state;
    if (plugin == nullptr || target == nullptr) return false;
    if (std::strcmp(target, "REDUCE_NODE_RATE") == 0) return temperature_at_least(metrics, num_metrics, 70.0);
    if (std::strcmp(target, "SUBSAMPLE_SENSOR_TOPICS") == 0) return temperature_at_least(metrics, num_metrics, 75.0);
    if (std::strcmp(target, "LOWER_QOS_RELIABILITY_DEPTH") == 0) return temperature_at_least(metrics, num_metrics, 80.0);
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target,
                                const CTelemetryMetric* metrics, size_t num_metrics) {
    if (plugin == nullptr || state == nullptr || target == nullptr) return false;
    if (std::strcmp(state, "LOWER_QOS_RELIABILITY_DEPTH") == 0 &&
        std::strcmp(target, "SUBSAMPLE_SENSOR_TOPICS") == 0) return temperature_below(metrics, num_metrics, 77.0);
    if (std::strcmp(state, "SUBSAMPLE_SENSOR_TOPICS") == 0 &&
        std::strcmp(target, "REDUCE_NODE_RATE") == 0) return temperature_below(metrics, num_metrics, 72.0);
    if (std::strcmp(state, "REDUCE_NODE_RATE") == 0 &&
        std::strcmp(target, "NOMINAL") == 0) return temperature_below(metrics, num_metrics, 67.0);
    return false;
}

CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return nullptr;
    auto* profile = new CResourceProfile{};
    // This is the memory of the declarative in-process representation.  It
    // does not report a ROS process, node, transport queue, or device cost.
    profile->expected_memory_bytes = sizeof(ARISEPluginHandle);
    profile->expected_storage_bytes = 0;
    profile->compute_units = new const char*[1]{"host-cpu"};
    profile->num_compute_units = 1;
    return profile;
}

void arise_plugin_free_resources(CResourceProfile* profile) {
    if (profile == nullptr) return;
    delete[] profile->compute_units;
    delete profile;
}

void arise_plugin_run_calibration_harness(ARISEPluginHandle* plugin, const char* model_id,
                                          size_t sample_count, CCalibrationSample* out_buffer) {
    (void)plugin;
    (void)model_id;
    // This plugin has neither an inference model nor a runnable ROS node.
    // NaN explicitly denotes that a model-latency sample is unavailable.
    if (out_buffer == nullptr) return;
    for (size_t index = 0; index < sample_count; ++index) {
        out_buffer[index].latency_ms = std::numeric_limits<double>::quiet_NaN();
    }
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (plugin == nullptr || action_name == nullptr) return;
    std::lock_guard<std::mutex> lock(plugin->mutex);
    if (std::strcmp(action_name, "REDUCE_NODE_RATE") == 0) {
        double target_rate_hz = 50.0;
        if (payload != nullptr && payload->type == ARISE_ACTION_RATE_CHANGE &&
            std::isfinite(payload->data.rate_change.target_rate) && payload->data.rate_change.target_rate > 0.0F) {
            target_rate_hz = payload->data.rate_change.target_rate;
        }
        target_rate_hz = std::clamp(target_rate_hz, 1.0, kNominalNodeRateHz);
        plugin->node_execution_rate_hz = std::min(plugin->node_execution_rate_hz, target_rate_hz);
    } else if (std::strcmp(action_name, "SUBSAMPLE_SENSOR_TOPICS") == 0) {
        double requested_factor = 2.0;
        if (payload != nullptr && payload->type == ARISE_ACTION_QUALITY_SCALE &&
            std::isfinite(payload->data.quality_scale.scale) && payload->data.quality_scale.scale >= 1.0F) {
            requested_factor = payload->data.quality_scale.scale;
        }
        const int factor = std::clamp(static_cast<int>(std::ceil(requested_factor)), 1, 64);
        plugin->sensor_subsample_factor = std::max(plugin->sensor_subsample_factor, factor);
    } else if (std::strcmp(action_name, "LOWER_QOS_RELIABILITY_DEPTH") == 0) {
        plugin->qos_reliable = false;
        plugin->qos_depth = kDegradedQosDepth;
    } else if (std::strcmp(action_name, "RESTORE_NOMINAL") == 0 || std::strcmp(action_name, "NOMINAL") == 0) {
        plugin->node_execution_rate_hz = kNominalNodeRateHz;
        plugin->sensor_subsample_factor = 1;
        plugin->qos_reliable = true;
        plugin->qos_depth = kNominalQosDepth;
    }
}

size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys) {
    if (plugin == nullptr || out_keys == nullptr) return 0;
    constexpr size_t key_count = 2;
    auto* keys = static_cast<const char**>(std::calloc(key_count + 1, sizeof(const char*)));
    if (keys == nullptr) return 0;
    keys[0] = duplicate_string("temp_cpu");
    keys[1] = duplicate_string("power_total");
    if (keys[0] == nullptr || keys[1] == nullptr) {
        std::free(const_cast<char*>(keys[0]));
        std::free(const_cast<char*>(keys[1]));
        std::free(keys);
        return 0;
    }
    *out_keys = keys;
    return key_count;
}

void arise_plugin_free_telemetry_keys(const char** keys) {
    if (keys == nullptr) return;
    for (size_t index = 0; keys[index] != nullptr; ++index) std::free(const_cast<char*>(keys[index]));
    std::free(keys);
}

size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints) {
    if (plugin == nullptr || out_hints == nullptr) return 0;
    std::lock_guard<std::mutex> lock(plugin->mutex);
    CQoSHint* hints = make_hints(snapshot(*plugin));
    if (hints == nullptr) return 0;
    *out_hints = hints;
    return kHintCount;
}

void arise_plugin_free_qos_hints(CQoSHint* hints) {
    if (hints == nullptr) return;
    for (size_t index = 0; hints[index].key != nullptr || hints[index].value != nullptr; ++index) {
        std::free(const_cast<char*>(hints[index].key));
        std::free(const_cast<char*>(hints[index].value));
    }
    std::free(hints);
}

// There is no model or backend in this deliberately non-ROS workload
// abstraction.  Returning null is the accurate ABI signal; callers must not
// mistake a generic profile for an ML/ROS inference service.
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    (void)plugin;
    (void)backend_name;
    return nullptr;
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) { (void)backend; }

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    (void)backend;
    (void)model_id;
    (void)model_path;
    return nullptr;
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    (void)backend;
    (void)model;
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    (void)backend;
    (void)model;
    (void)inputs;
    (void)num_inputs;
    (void)outputs;
    (void)num_outputs;
    return -1;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle*, ARISEModelHandle*) { return 0U; }

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || out_inputs == nullptr) return -1;
    std::string source;
    {
        std::lock_guard<std::mutex> lock(plugin->mutex);
        source = plugin->state_path;
    }
    std::vector<float> state;
    if (source.empty() || !arise::wal::input_detail::read_csv_row(source, 48, &state)) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "robot_state", 0, {1, 48}, state.data(), state.size() * sizeof(float));
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

} // extern "C"
