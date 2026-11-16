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
constexpr int kRateLimited = -2;
constexpr std::array<int64_t, 2> kStateShape{1, 48};
constexpr std::array<int64_t, 2> kActionShape{1, 12};
constexpr std::chrono::milliseconds kDegradedMinimumInterval{200};

struct PolicySchema {
    std::string input_name;
    std::string output_name;
};

} // namespace

struct RLBackend;

struct ARISEPluginHandle {
    bool initialized{false};
    RLBackend* active_backend{nullptr};
    std::string state_path;
};

struct RLBackend {
    ARISEPluginHandle* owner{nullptr};
    // Handles own the loaded policy sessions. The engine is deliberately last
    // so its worker joins before those sessions are destroyed.
    std::unordered_map<arise::backend::IModelHandle*, std::unique_ptr<arise::backend::IModelHandle>> model_handles;
    std::unordered_map<arise::backend::IModelHandle*, std::string> resolved_model_paths;
    std::unordered_map<arise::backend::IModelHandle*, PolicySchema> model_schemas;
    std::mutex rate_mutex;
    std::chrono::milliseconds minimum_inference_interval{0};
    std::chrono::steady_clock::time_point last_inference_start{};
    arise::backend::ONNXEngine engine;
};

static ARISEPluginManifest g_manifest = {
    "Reinforcement Learning Policy Plugin",
    "8da04d03-c0ce-42d0-a55d-8514b151ddf9",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "ReinforcementLearning",
    "ONNX",
    "Metrics,StateGraph,Backend,AsyncInference,WorkloadInput",
    "6.0",
    "ARISE Team"
};

namespace {

bool inspect_policy_schema(arise::backend::IModelHandle* handle, PolicySchema* schema) {
    auto* onnx_handle = dynamic_cast<arise::backend::ONNXModelHandle*>(handle);
    if (onnx_handle == nullptr || schema == nullptr) return false;
#ifdef HAS_ONNX
    try {
        auto& session = onnx_handle->get_session();
        if (session.GetInputCount() != 1 || session.GetOutputCount() != 1 ||
            onnx_handle->get_input_names().size() != 1 || onnx_handle->get_output_names().size() != 1 ||
            onnx_handle->get_input_names()[0] != "obs" || onnx_handle->get_output_names()[0] != "actions") return false;
        // The tensor-shape wrapper is non-owning; retain both TypeInfo values.
        const auto input_type_info = session.GetInputTypeInfo(0);
        const auto output_type_info = session.GetOutputTypeInfo(0);
        const auto input = input_type_info.GetTensorTypeAndShapeInfo();
        const auto output = output_type_info.GetTensorTypeAndShapeInfo();
        if (input.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            output.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            input.GetShape().size() != kStateShape.size() || output.GetShape().size() != kActionShape.size() ||
            input.GetShape()[1] != kStateShape[1] || output.GetShape()[1] != kActionShape[1]) return false;
        *schema = {onnx_handle->get_input_names()[0], onnx_handle->get_output_names()[0]};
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

bool reserve_inference_slot(RLBackend* backend) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (backend->minimum_inference_interval.count() > 0 &&
        backend->last_inference_start != std::chrono::steady_clock::time_point{} &&
        now - backend->last_inference_start < backend->minimum_inference_interval) return false;
    backend->last_inference_start = now;
    return true;
}

void set_maximum_inference_rate(RLBackend* backend, std::chrono::milliseconds interval) {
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
        config_json, "state_path", "ARISE_RL_STATE_PATH",
        {"/var/lib/arise/data/rl_go1_velocity_states.csv",
         "./tests/fixtures/rl_go1_velocity_states.csv", "../tests/fixtures/rl_go1_velocity_states.csv"});
    if (!source) return -1;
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
    *out_metrics = new CMetricDef[4];
    (*out_metrics)[0] = {"policy_latency_ms", 2, "ms"};
    (*out_metrics)[1] = {"policy_inferences_per_sec", 0, "inferences/sec"};
    (*out_metrics)[2] = {"policy_state_dimension", 3, "features"};
    (*out_metrics)[3] = {"policy_action_dimension", 3, "actions"};
    return 4;
}
void arise_plugin_free_metrics(CMetricDef* metrics) { delete[] metrics; }

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return nullptr;
    auto* graph = new CStateGraph();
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
    graph->nodes[0].escalations[2] = {"REDUCE_POLICY_FREQUENCY", 0};
    make_node(graph->nodes[1], "REDUCE_POLICY_FREQUENCY", 2, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};
    make_node(graph->nodes[2], "EMERGENCY", 1, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].recoveries[0] = {"REDUCE_POLICY_FREQUENCY", 45};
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
        if (std::string(target) == "REDUCE_POLICY_FREQUENCY") return metrics[index].value >= 74.0;
        return false;
    }
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target,
                                const CTelemetryMetric* metrics, size_t num_metrics) {
    if (plugin == nullptr || state == nullptr || target == nullptr || metrics == nullptr) return false;
    for (size_t index = 0; index < num_metrics; ++index) {
        if (metrics[index].key == nullptr || std::string(metrics[index].key) != "temp_cpu") continue;
        if (std::string(state) == "EMERGENCY" && std::string(target) == "REDUCE_POLICY_FREQUENCY") return metrics[index].value < 78.0;
        if (std::string(state) == "REDUCE_POLICY_FREQUENCY" && std::string(target) == "NOMINAL") return metrics[index].value < 68.0;
        return false;
    }
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (plugin == nullptr || plugin->active_backend == nullptr || action_name == nullptr) return;
    const std::string action(action_name);
    if (action == "REDUCE_POLICY_FREQUENCY") {
        auto interval = kDegradedMinimumInterval;
        if (payload != nullptr && payload->type == ARISE_ACTION_RATE_CHANGE &&
            std::isfinite(payload->data.rate_change.target_rate) && payload->data.rate_change.target_rate > 0.0F) {
            interval = std::chrono::milliseconds(std::max<int64_t>(static_cast<int64_t>(std::ceil(1000.0 / payload->data.rate_change.target_rate)), 1));
        }
        set_maximum_inference_rate(plugin->active_backend, interval);
    } else if (action == "RESTORE_NOMINAL" || action == "NOMINAL") {
        set_maximum_inference_rate(plugin->active_backend, std::chrono::milliseconds{0});
    }
}

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (plugin == nullptr || backend_name == nullptr ||
        (std::strcmp(backend_name, "ONNX") != 0 && std::strcmp(backend_name, "onnx") != 0)) return nullptr;
    auto* backend = new RLBackend();
    backend->owner = plugin;
    plugin->active_backend = backend;
    return reinterpret_cast<ARISEBackendHandle*>(backend);
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* rl_backend = reinterpret_cast<RLBackend*>(backend);
    if (rl_backend != nullptr && rl_backend->owner != nullptr && rl_backend->owner->active_backend == rl_backend) {
        rl_backend->owner->active_backend = nullptr;
    }
    delete rl_backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    const auto resolved = arise::backend::resolve_model_file(model_id, model_path);
    if (!resolved) return nullptr;
    auto* rl_backend = reinterpret_cast<RLBackend*>(backend);
    auto loaded = rl_backend->engine.load_model(model_id, resolved.value());
    if (!loaded) return nullptr;
    auto handle = std::move(loaded.value());
    PolicySchema schema;
    if (!inspect_policy_schema(handle.get(), &schema)) return nullptr;
    auto* raw_handle = handle.get();
    rl_backend->model_handles.emplace(raw_handle, std::move(handle));
    rl_backend->resolved_model_paths.emplace(raw_handle, resolved.value());
    rl_backend->model_schemas.emplace(raw_handle, std::move(schema));
    return reinterpret_cast<ARISEModelHandle*>(raw_handle);
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return;
    auto* rl_backend = reinterpret_cast<RLBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    rl_backend->model_schemas.erase(handle);
    rl_backend->resolved_model_paths.erase(handle);
    rl_backend->model_handles.erase(handle);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || inputs == nullptr || outputs == nullptr || num_inputs != 1 || num_outputs != 1 ||
        inputs[0].name == nullptr || std::string(inputs[0].name) != "obs" || inputs[0].shape == nullptr ||
        inputs[0].num_dims != kStateShape.size() || inputs[0].data_type != kCAbiFloat32 || inputs[0].data == nullptr) return -1;
    for (size_t dimension = 0; dimension < kStateShape.size(); ++dimension) {
        if (inputs[0].shape[dimension] != kStateShape[dimension]) return -1;
    }
    const size_t input_bytes = static_cast<size_t>(kStateShape[0] * kStateShape[1]) * sizeof(float);
    if (inputs[0].data_size != input_bytes) return -1;
    auto* rl_backend = reinterpret_cast<RLBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    const auto schema = rl_backend->model_schemas.find(handle);
    if (schema == rl_backend->model_schemas.end() || !rl_backend->model_handles.contains(handle)) return -1;
    if (!reserve_inference_slot(rl_backend)) return kRateLimited;

    arise::backend::Tensor state;
    state.name = schema->second.input_name;
    state.shape.assign(kStateShape.begin(), kStateShape.end());
    state.data_type = arise::backend::DataType::Float32;
    state.data = std::span<uint8_t>(static_cast<uint8_t*>(inputs[0].data), input_bytes);
    arise::backend::InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {state};
    const auto submitted = rl_backend->engine.submit(std::move(request));
    if (!submitted) return -1;
    const auto completed = rl_backend->engine.wait(submitted.value(), std::chrono::seconds(30));
    if (!completed || completed.value().status != arise::backend::InferenceStatus::Completed || completed.value().outputs.size() != 1) return -1;
    const auto& action = completed.value().outputs.front();
    const size_t output_bytes = static_cast<size_t>(kActionShape[0] * kActionShape[1]) * sizeof(float);
    if (action.name != schema->second.output_name || action.data_type != arise::backend::DataType::Float32 ||
        action.shape != std::vector<int64_t>(kActionShape.begin(), kActionShape.end()) || action.data.size_bytes() != output_bytes) return -1;
    if (outputs[0].data != nullptr && outputs[0].data_size < output_bytes) return -1;
    if (outputs[0].data == nullptr) {
        outputs[0].data = std::malloc(output_bytes);
        if (outputs[0].data == nullptr) return -1;
    }
    std::memcpy(outputs[0].data, action.data.data(), output_bytes);
    outputs[0].name = "actions";
    outputs[0].shape = kActionShape.data();
    outputs[0].num_dims = kActionShape.size();
    outputs[0].data_type = kCAbiFloat32;
    outputs[0].data_size = output_bytes;
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return 0U;
    auto* rl_backend = reinterpret_cast<RLBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    return rl_backend->model_schemas.contains(handle) ? 1U : 0U;
}

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || plugin->state_path.empty()) return -1;
    std::vector<float> values;
    if (!arise::wal::input_detail::read_csv_row(plugin->state_path, kStateShape[1], &values)) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "obs", kCAbiFloat32, {kStateShape[0], kStateShape[1]}, values.data(), values.size() * sizeof(float));
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

} // extern "C"
