#include "arise/backend/model_resolver.hpp"
#include "arise/wal/plugin_abi.h"
#include "arise/wal/input_provider_utils.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr int kCAbiFloat32 = 0;
constexpr int kRateLimited = -2;
constexpr std::array<int64_t, 2> kVectorShape{1, 3};
constexpr std::array<int64_t, 2> kScalarShape{1, 1};
constexpr std::array<const char*, 3> kSensorNames{"imu", "wheel_odometry", "gps"};
constexpr std::array<const char*, 3> kOutputNames{"fused_state", "sensor_weights", "innovation_rms"};
constexpr std::chrono::milliseconds kDegradedMinimumInterval{200};

ARISEPluginManifest g_manifest = {
    "Weighted Sensor Fusion Plugin",
    "04f10b50-8c84-4d69-bd3d-329442dc72fb",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "SensorFusion",
    "WeightedFusionCPU",
    "Metrics,StateGraph,Backend,AsyncCallerSafe,WeightedSensorFusion,WorkloadInput",
    "6.0",
    "ARISE Team"
};

bool finite_vector(const float* values) {
    return values != nullptr && std::all_of(values, values + 3, [](float value) { return std::isfinite(value); });
}

bool expected_vector_tensor(const CTensor& tensor, const char* name) {
    return tensor.name != nullptr && std::strcmp(tensor.name, name) == 0 && tensor.shape != nullptr &&
           tensor.num_dims == kVectorShape.size() && tensor.shape[0] == kVectorShape[0] &&
           tensor.shape[1] == kVectorShape[1] && tensor.data_type == kCAbiFloat32 &&
           tensor.data_size == sizeof(float) * 3 && finite_vector(static_cast<const float*>(tensor.data));
}

bool has_algorithm_marker(const std::string& content) {
    return content.find("\"algorithm\"") != std::string::npos &&
           content.find("\"weighted_scalar_fusion\"") != std::string::npos;
}

bool parse_number(const std::string& content, const char* key, double* out) {
    if (out == nullptr) return false;
    const std::string quoted_key = "\"" + std::string(key) + "\"";
    const size_t key_position = content.find(quoted_key);
    if (key_position == std::string::npos) return false;
    const size_t colon = content.find(':', key_position + quoted_key.size());
    if (colon == std::string::npos) return false;
    const char* begin = content.c_str() + colon + 1;
    char* end = nullptr;
    const double value = std::strtod(begin, &end);
    if (begin == end || !std::isfinite(value) || value <= 0.0) return false;
    *out = value;
    return true;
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

struct ARISEModelHandle {
    std::array<double, 3> nominal_weights{};
    std::string resolved_config_path;
};

struct ARISEPluginHandle;

struct ARISEBackendHandle {
    ARISEPluginHandle* owner{nullptr};
    std::mutex models_mutex;
    // The shared ownership lets an in-flight fusion retain immutable config
    // even if a different caller unloads its public handle concurrently.
    std::unordered_map<ARISEModelHandle*, std::shared_ptr<ARISEModelHandle>> models;
    std::mutex rate_mutex;
    std::chrono::milliseconds minimum_fusion_interval{0};
    std::chrono::steady_clock::time_point last_fusion_start{};
};

struct ARISEPluginHandle {
    bool initialized{false};
    ARISEBackendHandle* active_backend{nullptr};
    std::string streams_path;
};

namespace {

bool reserve_fusion_slot(ARISEBackendHandle* backend) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (backend->minimum_fusion_interval.count() > 0 &&
        backend->last_fusion_start != std::chrono::steady_clock::time_point{} &&
        now - backend->last_fusion_start < backend->minimum_fusion_interval) {
        return false;
    }
    backend->last_fusion_start = now;
    return true;
}

void set_maximum_fusion_rate(ARISEBackendHandle* backend, std::chrono::milliseconds interval) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    backend->minimum_fusion_interval = interval;
    backend->last_fusion_start = std::chrono::steady_clock::time_point{};
}

bool copy_sensor_inputs(const CTensor* inputs, size_t num_inputs, std::array<std::array<float, 3>, 3>* sensor_values,
                        std::array<bool, 3>* present) {
    if (inputs == nullptr || sensor_values == nullptr || present == nullptr || num_inputs < 2 || num_inputs > 3) return false;
    *present = {false, false, false};
    for (size_t input_index = 0; input_index < num_inputs; ++input_index) {
        bool matched = false;
        for (size_t sensor_index = 0; sensor_index < kSensorNames.size(); ++sensor_index) {
            if (!expected_vector_tensor(inputs[input_index], kSensorNames[sensor_index])) continue;
            if ((*present)[sensor_index]) return false;
            std::memcpy((*sensor_values)[sensor_index].data(), inputs[input_index].data, sizeof(float) * 3);
            (*present)[sensor_index] = true;
            matched = true;
            break;
        }
        if (!matched) return false;
    }
    return std::count(present->begin(), present->end(), true) >= 2;
}

bool prepare_output(CTensor* output, const char* name, const std::array<int64_t, 2>& shape, const void* source, size_t bytes,
                    bool* allocated_by_plugin) {
    if (output == nullptr || allocated_by_plugin == nullptr) return false;
    *allocated_by_plugin = false;
    if (output->data != nullptr && output->data_size < bytes) return false;
    if (output->data == nullptr) {
        output->data = std::malloc(bytes);
        if (output->data == nullptr) return false;
        *allocated_by_plugin = true;
    }
    std::memcpy(output->data, source, bytes);
    output->name = name;
    output->shape = shape.data();
    output->num_dims = shape.size();
    output->data_type = kCAbiFloat32;
    output->data_size = bytes;
    return true;
}

void free_new_outputs(CTensor* outputs, const std::array<bool, 3>& allocated_by_plugin, size_t allocated_count) {
    if (outputs == nullptr) return;
    for (size_t index = 0; index < allocated_count; ++index) {
        if (allocated_by_plugin[index]) {
            std::free(outputs[index].data);
            outputs[index].data = nullptr;
            outputs[index].data_size = 0;
        }
    }
}

} // namespace

extern "C" {

const ARISEPluginManifest* arise_plugin_manifest(void) { return &g_manifest; }

ARISEPluginHandle* arise_plugin_create(void) { return new ARISEPluginHandle(); }

void arise_plugin_destroy(ARISEPluginHandle* plugin) {
    if (plugin != nullptr && plugin->active_backend != nullptr) plugin->active_backend->owner = nullptr;
    delete plugin;
}

int arise_plugin_initialize(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return -1;
    plugin->initialized = true;
    return 0;
}

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) {
    if (plugin == nullptr) return -1;
    const auto source = arise::wal::input_detail::configured_existing_file(
        config_json, "streams_path", "ARISE_SENSOR_FUSION_STREAMS_PATH",
        {"/var/lib/arise/data/sensor_fusion_streams.csv",
         "./tests/fixtures/sensor_fusion_streams.csv", "../tests/fixtures/sensor_fusion_streams.csv"});
    if (!source) return -1;
    plugin->streams_path = *source;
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
        {"sensor_fusion_latency_ms", 2, "ms"},
        {"sensor_fusion_rate_hz", 0, "fusions/sec"},
        {"sensor_fusion_active_sensor_count", 3, "sensors"},
        {"sensor_fusion_innovation_rms", 3, "state-units"},
        {"sensor_fusion_state_dimension", 3, "axes"},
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
    graph->nodes[0].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[0].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[0].escalations[2] = {"REDUCE_FUSION_FREQUENCY", 0};
    make_node(graph->nodes[1], "REDUCE_FUSION_FREQUENCY", 2, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};
    make_node(graph->nodes[2], "EMERGENCY", 1, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].recoveries[0] = {"REDUCE_FUSION_FREQUENCY", 45};
    make_node(graph->nodes[3], "SHUTDOWN", 0, 0);
    return graph;
}

void arise_plugin_free_graph(CStateGraph* graph) { free_graph(graph); }

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target,
                                  const CTelemetryMetric* metrics, size_t num_metrics) {
    (void)state;
    if (plugin == nullptr || target == nullptr) return false;
    if (std::strcmp(target, "SHUTDOWN") == 0) return temperature_at_least(metrics, num_metrics, 85.0);
    if (std::strcmp(target, "EMERGENCY") == 0) return temperature_at_least(metrics, num_metrics, 80.0);
    if (std::strcmp(target, "REDUCE_FUSION_FREQUENCY") == 0) return temperature_at_least(metrics, num_metrics, 74.0);
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target,
                                const CTelemetryMetric* metrics, size_t num_metrics) {
    if (plugin == nullptr || state == nullptr || target == nullptr) return false;
    if (std::strcmp(state, "EMERGENCY") == 0 && std::strcmp(target, "REDUCE_FUSION_FREQUENCY") == 0) {
        return temperature_below(metrics, num_metrics, 78.0);
    }
    if (std::strcmp(state, "REDUCE_FUSION_FREQUENCY") == 0 && std::strcmp(target, "NOMINAL") == 0) {
        return temperature_below(metrics, num_metrics, 68.0);
    }
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (plugin == nullptr || plugin->active_backend == nullptr || action_name == nullptr) return;
    if (std::strcmp(action_name, "REDUCE_FUSION_FREQUENCY") == 0) {
        auto interval = kDegradedMinimumInterval;
        if (payload != nullptr && payload->type == ARISE_ACTION_RATE_CHANGE &&
            std::isfinite(payload->data.rate_change.target_rate) && payload->data.rate_change.target_rate > 0.0F) {
            interval = std::chrono::milliseconds(std::max<int64_t>(
                static_cast<int64_t>(std::ceil(1000.0 / payload->data.rate_change.target_rate)), 1));
        }
        set_maximum_fusion_rate(plugin->active_backend, interval);
    } else if (std::strcmp(action_name, "RESTORE_NOMINAL") == 0 || std::strcmp(action_name, "NOMINAL") == 0) {
        set_maximum_fusion_rate(plugin->active_backend, std::chrono::milliseconds{0});
    }
}

CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return nullptr;
    auto* profile = new CResourceProfile{};
    profile->expected_memory_bytes = sizeof(ARISEBackendHandle) + sizeof(ARISEModelHandle);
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
    // Calibration has no sensor samples in the generic ABI.  Rather than
    // fabricate timing data, signal unavailable samples explicitly.
    if (out_buffer == nullptr) return;
    for (size_t index = 0; index < sample_count; ++index) {
        out_buffer[index].latency_ms = std::numeric_limits<double>::quiet_NaN();
    }
}

size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys) {
    if (plugin == nullptr || out_keys == nullptr) return 0;
    static const char* const keys[] = {"temp_cpu", "power_total"};
    auto* copied = new const char*[2]{keys[0], keys[1]};
    *out_keys = copied;
    return 2;
}

void arise_plugin_free_telemetry_keys(const char** keys) { delete[] keys; }

size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints) {
    if (plugin == nullptr || out_hints == nullptr) return 0;
    *out_hints = new CQoSHint[3]{
        {"algorithm", "weighted_scalar_fusion"},
        {"required_sensor_streams", "imu,wheel_odometry,gps (two minimum)"},
        {"fusion_state_dimension", "3"},
    };
    return 3;
}

void arise_plugin_free_qos_hints(CQoSHint* hints) { delete[] hints; }

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (plugin == nullptr || backend_name == nullptr ||
        (std::strcmp(backend_name, "WeightedFusionCPU") != 0 && std::strcmp(backend_name, "weighted_fusion") != 0)) return nullptr;
    auto* backend = new ARISEBackendHandle();
    backend->owner = plugin;
    plugin->active_backend = backend;
    return backend;
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    if (backend != nullptr && backend->owner != nullptr && backend->owner->active_backend == backend) {
        backend->owner->active_backend = nullptr;
    }
    delete backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    const auto resolved = arise::backend::resolve_model_file(model_id, model_path);
    if (!resolved) return nullptr;
    std::ifstream file(resolved.value());
    if (!file) return nullptr;
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    double state_dimension = 0.0;
    if (!has_algorithm_marker(content) || !parse_number(content, "state_dimension", &state_dimension) || state_dimension != 3.0) return nullptr;
    auto model = std::make_shared<ARISEModelHandle>();
    if (!parse_number(content, "imu_weight", &model->nominal_weights[0]) ||
        !parse_number(content, "wheel_odometry_weight", &model->nominal_weights[1]) ||
        !parse_number(content, "gps_weight", &model->nominal_weights[2])) return nullptr;
    const double sum = model->nominal_weights[0] + model->nominal_weights[1] + model->nominal_weights[2];
    if (!std::isfinite(sum) || sum <= 0.0) return nullptr;
    for (double& weight : model->nominal_weights) weight /= sum;
    model->resolved_config_path = resolved.value();
    ARISEModelHandle* raw = model.get();
    std::lock_guard<std::mutex> lock(backend->models_mutex);
    backend->models.emplace(raw, std::move(model));
    return raw;
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return;
    std::lock_guard<std::mutex> lock(backend->models_mutex);
    backend->models.erase(model);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || outputs == nullptr || num_outputs != kOutputNames.size()) return -1;
    std::shared_ptr<ARISEModelHandle> fusion_model;
    {
        std::lock_guard<std::mutex> lock(backend->models_mutex);
        const auto found = backend->models.find(model);
        if (found == backend->models.end()) return -1;
        fusion_model = found->second;
    }
    std::array<std::array<float, 3>, 3> sensor_values{};
    std::array<bool, 3> present{};
    if (!copy_sensor_inputs(inputs, num_inputs, &sensor_values, &present)) return -1;
    if (!reserve_fusion_slot(backend)) return kRateLimited;

    std::array<float, 3> normalized_weights{};
    double active_weight_sum = 0.0;
    for (size_t sensor_index = 0; sensor_index < present.size(); ++sensor_index) {
        if (present[sensor_index]) active_weight_sum += fusion_model->nominal_weights[sensor_index];
    }
    if (!std::isfinite(active_weight_sum) || active_weight_sum <= 0.0) return -1;
    for (size_t sensor_index = 0; sensor_index < present.size(); ++sensor_index) {
        normalized_weights[sensor_index] = present[sensor_index]
            ? static_cast<float>(fusion_model->nominal_weights[sensor_index] / active_weight_sum) : 0.0F;
    }
    std::array<float, 3> fused_state{};
    for (size_t axis = 0; axis < fused_state.size(); ++axis) {
        for (size_t sensor_index = 0; sensor_index < present.size(); ++sensor_index) {
            fused_state[axis] += normalized_weights[sensor_index] * sensor_values[sensor_index][axis];
        }
    }
    double squared_error_sum = 0.0;
    size_t residual_count = 0;
    for (size_t sensor_index = 0; sensor_index < present.size(); ++sensor_index) {
        if (!present[sensor_index]) continue;
        for (size_t axis = 0; axis < fused_state.size(); ++axis) {
            const double residual = static_cast<double>(sensor_values[sensor_index][axis]) - fused_state[axis];
            squared_error_sum += static_cast<double>(normalized_weights[sensor_index]) * residual * residual;
            ++residual_count;
        }
    }
    const std::array<float, 1> innovation_rms{
        static_cast<float>(std::sqrt(squared_error_sum / static_cast<double>(residual_count)))};
    if (!std::isfinite(innovation_rms[0])) return -1;
    std::array<bool, 3> allocated_by_plugin{};
    if (!prepare_output(&outputs[0], kOutputNames[0], kVectorShape, fused_state.data(), sizeof(fused_state), &allocated_by_plugin[0])) return -1;
    if (!prepare_output(&outputs[1], kOutputNames[1], kVectorShape, normalized_weights.data(), sizeof(normalized_weights), &allocated_by_plugin[1])) {
        free_new_outputs(outputs, allocated_by_plugin, 1); return -1;
    }
    if (!prepare_output(&outputs[2], kOutputNames[2], kScalarShape, innovation_rms.data(), sizeof(innovation_rms), &allocated_by_plugin[2])) {
        free_new_outputs(outputs, allocated_by_plugin, 2); return -1;
    }
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return 0U;
    std::lock_guard<std::mutex> lock(backend->models_mutex);
    return backend->models.contains(model) ? kOutputNames.size() : 0U;
}

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || out_inputs == nullptr || plugin->streams_path.empty()) return -1;
    *out_inputs = {};
    std::vector<float> values;
    if (!arise::wal::input_detail::read_csv_row(plugin->streams_path, 9, &values)) return -1;

    auto* tensors = static_cast<CTensor*>(std::calloc(kSensorNames.size(), sizeof(CTensor)));
    if (tensors == nullptr) return -1;
    for (size_t index = 0; index < kSensorNames.size(); ++index) {
        auto* shape = static_cast<int64_t*>(std::malloc(kVectorShape.size() * sizeof(int64_t)));
        auto* data = std::malloc(3 * sizeof(float));
        if (shape == nullptr || data == nullptr) {
            std::free(shape);
            std::free(data);
            out_inputs->tensors = tensors;
            out_inputs->num_tensors = index;
            arise::wal::input_detail::free_workload_inputs(out_inputs);
            return -1;
        }
        std::memcpy(shape, kVectorShape.data(), kVectorShape.size() * sizeof(int64_t));
        std::memcpy(data, values.data() + index * 3, 3 * sizeof(float));
        tensors[index] = {kSensorNames[index], shape, kVectorShape.size(), kCAbiFloat32, data, 3 * sizeof(float)};
    }
    out_inputs->tensors = tensors;
    out_inputs->num_tensors = kSensorNames.size();
    return 0;
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

} // extern "C"
