#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/model_resolver.hpp"
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/input_provider_utils.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr int kCAbiFloat32 = 0;
constexpr int kCAbiInt64 = 4;
constexpr int kRateLimited = -2;
constexpr std::array<int64_t, 2> kInputShape{1, 7};
constexpr std::array<int64_t, 2> kOutputShape{1, 1};
constexpr std::array<const char*, 3> kOutputNames{"label", "scores", "score_samples"};
constexpr std::chrono::milliseconds kDegradedMinimumInterval{200};

struct IsolationForestSchema {
    std::string input_name;
    std::array<std::string, 3> output_names;
};

} // namespace

struct AnomalyBackend;

struct ARISEPluginHandle {
    bool initialized{false};
    AnomalyBackend* active_backend{nullptr};
    std::string observations_path;
};

struct AnomalyBackend {
    ARISEPluginHandle* owner{nullptr};
    // Handles own Ort::Session instances. engine is declared last so its
    // worker joins before sessions are released during reverse destruction.
    std::unordered_map<arise::backend::IModelHandle*, std::unique_ptr<arise::backend::IModelHandle>> model_handles;
    std::unordered_map<arise::backend::IModelHandle*, std::string> resolved_model_paths;
    std::unordered_map<arise::backend::IModelHandle*, IsolationForestSchema> model_schemas;
    std::mutex rate_mutex;
    std::chrono::milliseconds minimum_inference_interval{0};
    std::chrono::steady_clock::time_point last_inference_start{};
    arise::backend::ONNXEngine engine;
};

static ARISEPluginManifest g_manifest = {
    "Anomaly Detection Isolation Forest Plugin",
    "e910283c-1192-491a-a82f-8910129a81bc",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "AnomalyDetection",
    "ONNX",
    "Metrics,StateGraph,Backend,Calibration,AsyncInference,WorkloadInput",
    "6.0",
    "ARISE Team"
};

namespace {

bool is_single_value_shape(const std::vector<int64_t>& shape) {
    return shape.size() == kOutputShape.size() && shape[1] == kOutputShape[1];
}

bool inspect_isolation_forest_schema(arise::backend::IModelHandle* handle, IsolationForestSchema* schema) {
    auto* onnx_handle = dynamic_cast<arise::backend::ONNXModelHandle*>(handle);
    if (onnx_handle == nullptr || schema == nullptr) return false;

#ifdef HAS_ONNX
    try {
        auto& session = onnx_handle->get_session();
        if (session.GetInputCount() != 1 || session.GetOutputCount() != 3 ||
            onnx_handle->get_input_names().size() != 1 || onnx_handle->get_output_names().size() != 3 ||
            onnx_handle->get_input_names()[0] != "X" ||
            onnx_handle->get_output_names()[0] != "label" ||
            onnx_handle->get_output_names()[1] != "scores" ||
            onnx_handle->get_output_names()[2] != "score_samples") {
            return false;
        }
        // TypeInfo owns the metadata; TensorTypeAndShapeInfo is only a view.
        const auto input_type_info = session.GetInputTypeInfo(0);
        const auto input = input_type_info.GetTensorTypeAndShapeInfo();
        const auto input_shape = input.GetShape();
        if (input.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            input_shape.size() != kInputShape.size() || input_shape[1] != kInputShape[1]) {
            return false;
        }
        const std::array<ONNXTensorElementDataType, 3> expected_types{
            ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
            ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT,
        };
        for (size_t index = 0; index < expected_types.size(); ++index) {
            const auto output_type_info = session.GetOutputTypeInfo(index);
            const auto output = output_type_info.GetTensorTypeAndShapeInfo();
            if (output.GetElementType() != expected_types[index] || !is_single_value_shape(output.GetShape())) return false;
        }
        *schema = {onnx_handle->get_input_names()[0],
                   {onnx_handle->get_output_names()[0], onnx_handle->get_output_names()[1], onnx_handle->get_output_names()[2]}};
        return true;
    } catch (const std::exception&) {
        return false;
    }
#else
    (void)handle;
    (void)schema;
    return false;
#endif
}

bool reserve_inference_slot(AnomalyBackend* backend) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (backend->minimum_inference_interval.count() > 0 &&
        backend->last_inference_start != std::chrono::steady_clock::time_point{} &&
        now - backend->last_inference_start < backend->minimum_inference_interval) {
        return false;
    }
    backend->last_inference_start = now;
    return true;
}

void set_maximum_inference_rate(AnomalyBackend* backend, std::chrono::milliseconds interval) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    backend->minimum_inference_interval = interval;
    backend->last_inference_start = std::chrono::steady_clock::time_point{};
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

bool valid_output(const arise::backend::Tensor& tensor, const std::string& expected_name,
                  arise::backend::DataType expected_type, size_t expected_bytes) {
    return tensor.name == expected_name && tensor.data_type == expected_type &&
           tensor.shape == std::vector<int64_t>(kOutputShape.begin(), kOutputShape.end()) &&
           tensor.data.size_bytes() == expected_bytes;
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
        config_json, "observations_path", "ARISE_ANOMALY_OBSERVATIONS_PATH",
        {"/var/lib/arise/data/anomaly_jena_climate_vectors.csv",
         "./tests/fixtures/anomaly_jena_climate_vectors.csv", "../tests/fixtures/anomaly_jena_climate_vectors.csv"});
    if (!source) return -1;
    plugin->observations_path = *source;
    return 0;
}

int arise_plugin_start(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    if (plugin == nullptr || out_metrics == nullptr) return 0;
    *out_metrics = new CMetricDef[5];
    (*out_metrics)[0] = {"anomaly_inference_latency_ms", 2, "ms"};
    (*out_metrics)[1] = {"anomaly_inferences_per_sec", 0, "inferences/sec"};
    (*out_metrics)[2] = {"anomaly_decision_margin", 3, "score"};
    (*out_metrics)[3] = {"anomaly_threshold", 3, "score"};
    (*out_metrics)[4] = {"anomaly_feature_count", 3, "features"};
    return 5;
}

void arise_plugin_free_metrics(CMetricDef* metrics) { delete[] metrics; }

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return nullptr;
    auto* graph = new CStateGraph();
    graph->initial_state = "NOMINAL";
    graph->num_nodes = 4;
    graph->nodes = new CStateNode[graph->num_nodes]{};
    const auto make_node = [](CStateNode& node, const char* name, size_t escalation_count, size_t recovery_count) {
        node.name = name;
        node.num_escalations = escalation_count;
        node.escalations = escalation_count == 0 ? nullptr : new CStateTransition[escalation_count];
        node.num_recoveries = recovery_count;
        node.recoveries = recovery_count == 0 ? nullptr : new CStateTransition[recovery_count];
    };
    make_node(graph->nodes[0], "NOMINAL", 3, 0);
    graph->nodes[0].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[0].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[0].escalations[2] = {"REDUCE_INFERENCE_FREQUENCY", 0};
    make_node(graph->nodes[1], "REDUCE_INFERENCE_FREQUENCY", 2, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};
    make_node(graph->nodes[2], "EMERGENCY", 1, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].recoveries[0] = {"REDUCE_INFERENCE_FREQUENCY", 45};
    make_node(graph->nodes[3], "SHUTDOWN", 0, 0);
    return graph;
}

void arise_plugin_free_graph(CStateGraph* graph) { free_graph(graph); }

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target,
                                  const CTelemetryMetric* metrics, size_t num_metrics) {
    (void)state;
    if (plugin == nullptr || target == nullptr || metrics == nullptr) return false;
    for (size_t index = 0; index < num_metrics; ++index) {
        if (metrics[index].key == nullptr || std::string(metrics[index].key) != "temp_cpu") continue;
        if (std::string(target) == "SHUTDOWN") return metrics[index].value >= 85.0;
        if (std::string(target) == "EMERGENCY") return metrics[index].value >= 80.0;
        if (std::string(target) == "REDUCE_INFERENCE_FREQUENCY") return metrics[index].value >= 74.0;
        return false;
    }
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target,
                                const CTelemetryMetric* metrics, size_t num_metrics) {
    if (plugin == nullptr || state == nullptr || target == nullptr || metrics == nullptr) return false;
    for (size_t index = 0; index < num_metrics; ++index) {
        if (metrics[index].key == nullptr || std::string(metrics[index].key) != "temp_cpu") continue;
        const std::string current_state(state);
        const std::string next_state(target);
        if (current_state == "EMERGENCY" && next_state == "REDUCE_INFERENCE_FREQUENCY") return metrics[index].value < 78.0;
        if (current_state == "REDUCE_INFERENCE_FREQUENCY" && next_state == "NOMINAL") return metrics[index].value < 68.0;
        return false;
    }
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (plugin == nullptr || plugin->active_backend == nullptr || action_name == nullptr) return;
    const std::string action(action_name);
    if (action == "REDUCE_INFERENCE_FREQUENCY") {
        auto interval = kDegradedMinimumInterval;
        if (payload != nullptr && payload->type == ARISE_ACTION_RATE_CHANGE &&
            std::isfinite(payload->data.rate_change.target_rate) && payload->data.rate_change.target_rate > 0.0F) {
            const auto milliseconds = static_cast<int64_t>(std::ceil(1000.0 / payload->data.rate_change.target_rate));
            interval = std::chrono::milliseconds(std::max<int64_t>(milliseconds, 1));
        }
        set_maximum_inference_rate(plugin->active_backend, interval);
    } else if (action == "RESTORE_NOMINAL" || action == "NOMINAL") {
        set_maximum_inference_rate(plugin->active_backend, std::chrono::milliseconds{0});
    }
}

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (plugin == nullptr || backend_name == nullptr ||
        (std::strcmp(backend_name, "ONNX") != 0 && std::strcmp(backend_name, "onnx") != 0)) return nullptr;
    auto* backend = new AnomalyBackend();
    backend->owner = plugin;
    plugin->active_backend = backend;
    return reinterpret_cast<ARISEBackendHandle*>(backend);
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* anomaly_backend = reinterpret_cast<AnomalyBackend*>(backend);
    if (anomaly_backend != nullptr && anomaly_backend->owner != nullptr &&
        anomaly_backend->owner->active_backend == anomaly_backend) {
        anomaly_backend->owner->active_backend = nullptr;
    }
    delete anomaly_backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    const auto resolved = arise::backend::resolve_model_file(model_id, model_path);
    if (!resolved) return nullptr;
    auto* anomaly_backend = reinterpret_cast<AnomalyBackend*>(backend);
    auto loaded = anomaly_backend->engine.load_model(model_id, resolved.value());
    if (!loaded) return nullptr;
    auto handle = std::move(loaded.value());
    IsolationForestSchema schema;
    if (!inspect_isolation_forest_schema(handle.get(), &schema)) return nullptr;
    auto* raw_handle = handle.get();
    anomaly_backend->model_handles.emplace(raw_handle, std::move(handle));
    anomaly_backend->resolved_model_paths.emplace(raw_handle, resolved.value());
    anomaly_backend->model_schemas.emplace(raw_handle, std::move(schema));
    return reinterpret_cast<ARISEModelHandle*>(raw_handle);
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return;
    auto* anomaly_backend = reinterpret_cast<AnomalyBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    anomaly_backend->model_schemas.erase(handle);
    anomaly_backend->resolved_model_paths.erase(handle);
    anomaly_backend->model_handles.erase(handle);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || inputs == nullptr || outputs == nullptr || num_inputs != 1 || num_outputs != 3 ||
        inputs[0].name == nullptr || std::string(inputs[0].name) != "X" || inputs[0].shape == nullptr ||
        inputs[0].num_dims != kInputShape.size() || inputs[0].data_type != kCAbiFloat32 || inputs[0].data == nullptr) return -1;
    for (size_t dimension = 0; dimension < kInputShape.size(); ++dimension) {
        if (inputs[0].shape[dimension] != kInputShape[dimension]) return -1;
    }
    if (inputs[0].data_size != kInputShape[0] * kInputShape[1] * sizeof(float)) return -1;

    auto* anomaly_backend = reinterpret_cast<AnomalyBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    const auto schema = anomaly_backend->model_schemas.find(handle);
    if (schema == anomaly_backend->model_schemas.end() || !anomaly_backend->model_handles.contains(handle)) return -1;
    if (!reserve_inference_slot(anomaly_backend)) return kRateLimited;

    arise::backend::Tensor input_tensor;
    input_tensor.name = schema->second.input_name;
    input_tensor.shape.assign(kInputShape.begin(), kInputShape.end());
    input_tensor.data_type = arise::backend::DataType::Float32;
    input_tensor.data = std::span<uint8_t>(static_cast<uint8_t*>(inputs[0].data), inputs[0].data_size);
    arise::backend::InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {input_tensor};
    const auto submitted = anomaly_backend->engine.submit(std::move(request));
    if (!submitted) return -1;
    const auto completed = anomaly_backend->engine.wait(submitted.value(), std::chrono::seconds(30));
    if (!completed || completed.value().status != arise::backend::InferenceStatus::Completed || completed.value().outputs.size() != 3) return -1;

    const auto& model_outputs = completed.value().outputs;
    if (!valid_output(model_outputs[0], schema->second.output_names[0], arise::backend::DataType::Int64, sizeof(int64_t)) ||
        !valid_output(model_outputs[1], schema->second.output_names[1], arise::backend::DataType::Float32, sizeof(float)) ||
        !valid_output(model_outputs[2], schema->second.output_names[2], arise::backend::DataType::Float32, sizeof(float))) return -1;
    const std::array<size_t, 3> output_sizes{sizeof(int64_t), sizeof(float), sizeof(float)};
    for (size_t index = 0; index < output_sizes.size(); ++index) {
        if (outputs[index].data != nullptr && outputs[index].data_size < output_sizes[index]) return -1;
    }

    std::array<bool, 3> allocated{};
    for (size_t index = 0; index < output_sizes.size(); ++index) {
        if (outputs[index].data == nullptr) {
            outputs[index].data = std::malloc(output_sizes[index]);
            if (outputs[index].data == nullptr) {
                for (size_t cleanup = 0; cleanup < index; ++cleanup) {
                    if (allocated[cleanup]) {
                        std::free(outputs[cleanup].data);
                        outputs[cleanup].data = nullptr;
                    }
                }
                return -1;
            }
            allocated[index] = true;
        }
        std::memcpy(outputs[index].data, model_outputs[index].data.data(), output_sizes[index]);
        // Names are immutable ABI metadata, not caller-owned allocations.
        outputs[index].name = kOutputNames[index];
        outputs[index].shape = kOutputShape.data();
        outputs[index].num_dims = kOutputShape.size();
        outputs[index].data_type = index == 0 ? kCAbiInt64 : kCAbiFloat32;
        outputs[index].data_size = output_sizes[index];
    }
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return 0U;
    auto* anomaly_backend = reinterpret_cast<AnomalyBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    return anomaly_backend->model_schemas.contains(handle) ?
        kOutputNames.size() : 0U;
}

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || plugin->observations_path.empty()) return -1;
    std::vector<float> values;
    if (!arise::wal::input_detail::read_csv_row(plugin->observations_path, kInputShape[1], &values)) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "X", kCAbiFloat32, {kInputShape[0], kInputShape[1]}, values.data(), values.size() * sizeof(float));
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

} // extern "C"
