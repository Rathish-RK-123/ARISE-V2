#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/model_resolver.hpp"
#include "arise/backend/onnx_engine.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <string_view>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr int kCAbiFloat32 = 0;
constexpr int kRateLimited = -2;
constexpr int64_t kBatchSize = 1;
constexpr int64_t kHistoryLength = 512;
constexpr int64_t kChannelCount = 7;
constexpr int64_t kForecastHorizon = 96;
constexpr std::array<int64_t, 3> kInputShape{kBatchSize, kHistoryLength, kChannelCount};
constexpr std::array<int64_t, 3> kOutputShape{kBatchSize, kForecastHorizon, kChannelCount};
constexpr std::chrono::milliseconds kDegradedMinimumInterval{200};

struct PatchTSTSchema {
    std::string input_name;
    std::string output_name;
};

} // namespace

struct TimeSeriesBackend;

struct ARISEPluginHandle {
    bool initialized{false};
    TimeSeriesBackend* active_backend{nullptr};
    std::filesystem::path observed_series_path;
};

struct TimeSeriesBackend {
    ARISEPluginHandle* owner{nullptr};
    // Model handles outlive their requests. The engine is declared last so it
    // is destroyed first: its worker joins before any Ort::Session held by a
    // handle can be released.
    std::unordered_map<arise::backend::IModelHandle*, std::unique_ptr<arise::backend::IModelHandle>> model_handles;
    std::unordered_map<arise::backend::IModelHandle*, std::string> resolved_model_paths;
    std::unordered_map<arise::backend::IModelHandle*, PatchTSTSchema> model_schemas;
    std::mutex rate_mutex;
    std::chrono::milliseconds minimum_inference_interval{0};
    std::chrono::steady_clock::time_point last_inference_start{};
    arise::backend::ONNXEngine engine;
};

namespace {

ARISEPluginManifest g_manifest = {
    "Time-Series PatchTST Plugin",
    "c781912a-7182-41a9-b901-44129a0817bc",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "TimeSeriesForecasting",
    "ONNX",
    "Metrics,StateGraph,Backend,Calibration,AsyncInference",
    "6.0",
    "ARISE Team"
};

bool inspect_patchtst_schema(arise::backend::IModelHandle* handle, PatchTSTSchema* schema) {
    auto* onnx_handle = dynamic_cast<arise::backend::ONNXModelHandle*>(handle);
    if (onnx_handle == nullptr || schema == nullptr) return false;

#ifdef HAS_ONNX
    try {
        auto& session = onnx_handle->get_session();
        if (session.GetInputCount() != 1 || session.GetOutputCount() != 1) return false;
        // ConstTensorTypeAndShapeInfo is a non-owning C++ wrapper. Retain the
        // owning TypeInfo objects for the entire metadata inspection instead
        // of taking it from a temporary and reading a dangling wrapper.
        const auto input_type_info = session.GetInputTypeInfo(0);
        const auto output_type_info = session.GetOutputTypeInfo(0);
        const auto input = input_type_info.GetTensorTypeAndShapeInfo();
        const auto output = output_type_info.GetTensorTypeAndShapeInfo();
        const auto input_shape = input.GetShape();
        const auto output_shape = output.GetShape();
        if (onnx_handle->get_input_names().size() != 1 || onnx_handle->get_output_names().size() != 1 ||
            onnx_handle->get_input_names().front() != "past_values" ||
            onnx_handle->get_output_names().front() != "prediction_outputs" ||
            input.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            output.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
            input_shape.size() != kInputShape.size() || output_shape.size() != kOutputShape.size() ||
            input_shape[2] != kChannelCount || output_shape[1] != kForecastHorizon ||
            output_shape[2] != kChannelCount) {
            return false;
        }
        *schema = {onnx_handle->get_input_names().front(), onnx_handle->get_output_names().front()};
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

bool reserve_inference_slot(TimeSeriesBackend* backend) {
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

void set_maximum_inference_rate(TimeSeriesBackend* backend, std::chrono::milliseconds interval) {
    std::lock_guard<std::mutex> lock(backend->rate_mutex);
    backend->minimum_inference_interval = interval;
    // A newly selected rate applies from the next admission attempt. This is
    // important for recovery: it must undo both the state and its effect.
    backend->last_inference_start = std::chrono::steady_clock::time_point{};
}

std::optional<std::string> json_string_field(const char* json, const std::string_view field) {
    if (json == nullptr) return std::nullopt;
    const std::string value(json);
    const std::string key = "\"" + std::string(field) + "\"";
    const auto key_pos = value.find(key);
    if (key_pos == std::string::npos) return std::nullopt;
    const auto colon = value.find(':', key_pos + key.size());
    if (colon == std::string::npos) return std::nullopt;
    const auto quote = value.find('"', colon + 1);
    if (quote == std::string::npos) return std::nullopt;
    std::string decoded;
    bool escaped = false;
    for (size_t index = quote + 1; index < value.size(); ++index) {
        const char character = value[index];
        if (escaped) {
            if (character != '"' && character != '\\' && character != '/') return std::nullopt;
            decoded.push_back(character);
            escaped = false;
        } else if (character == '\\') {
            escaped = true;
        } else if (character == '"') {
            return decoded.empty() ? std::nullopt : std::optional<std::string>{std::move(decoded)};
        } else {
            decoded.push_back(character);
        }
    }
    return std::nullopt;
}

bool read_observed_series(const std::filesystem::path& path, std::vector<float>* values) {
    if (values == nullptr || path.empty()) return false;
    std::ifstream stream(path);
    if (!stream.is_open()) return false;
    values->clear();
    values->reserve(static_cast<size_t>(kHistoryLength * kChannelCount));
    std::string line;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream row(line);
        std::string item;
        size_t columns = 0;
        while (std::getline(row, item, ',')) {
            try {
                const float parsed = std::stof(item);
                if (!std::isfinite(parsed)) return false;
                values->push_back(parsed);
                ++columns;
            } catch (const std::exception&) {
                return false;
            }
        }
        if (columns != static_cast<size_t>(kChannelCount)) return false;
    }
    return values->size() == static_cast<size_t>(kHistoryLength * kChannelCount);
}

void free_graph(CStateGraph* graph) {
    if (graph == nullptr) return;
    for (size_t i = 0; i < graph->num_nodes; ++i) {
        delete[] graph->nodes[i].escalations;
        delete[] graph->nodes[i].recoveries;
    }
    delete[] graph->nodes;
    delete graph;
}

// Opt-in trigger points for thermal experiments. They can only LOWER the
// built-in 74/68 C limits, so a wrong value makes ARISE more cautious, never less.
struct ThrottleLimits { double throttle_c{74.0}; double recover_c{68.0}; };

std::optional<double> env_celsius(const char* name) {
    const char* text = std::getenv(name);
    if (text == nullptr || *text == '\0') return std::nullopt;
    char* end = nullptr;
    const double value = std::strtod(text, &end);
    if (end == text || *end != '\0' || !std::isfinite(value)) return std::nullopt;
    return value;
}

ThrottleLimits throttle_limits() {
    ThrottleLimits limits;
    const auto throttle = env_celsius("ARISE_TS_THROTTLE_C");
    if (!throttle || *throttle < 30.0 || *throttle > limits.throttle_c) return limits;
    limits.throttle_c = *throttle;
    limits.recover_c = std::min(limits.recover_c, *throttle - 3.0);
    if (const auto recover = env_celsius("ARISE_TS_RECOVER_C");
        recover && *recover >= 25.0 && *recover <= *throttle - 1.0 && *recover <= 68.0) {
        limits.recover_c = *recover;
    }
    return limits;
}

} // namespace

extern "C" {

const ARISEPluginManifest* arise_plugin_manifest(void) {
    return &g_manifest;
}

ARISEPluginHandle* arise_plugin_create(void) {
    return new ARISEPluginHandle();
}

void arise_plugin_destroy(ARISEPluginHandle* plugin) {
    if (plugin != nullptr && plugin->active_backend != nullptr) {
        plugin->active_backend->owner = nullptr;
    }
    delete plugin;
}

int arise_plugin_initialize(ARISEPluginHandle* plugin) {
    if (plugin == nullptr) return -1;
    plugin->initialized = true;
    if (const auto limits = throttle_limits(); limits.throttle_c < 74.0) {
        std::fprintf(stderr, "[timeseries] thermal limits lowered by environment: throttle %.1f C, recover %.1f C\n",
                     limits.throttle_c, limits.recover_c);
    }
    return 0;
}

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) {
    if (plugin == nullptr) return -1;
    const auto source_path = json_string_field(config_json, "source_path");
    if (source_path && !source_path->empty() && std::filesystem::is_regular_file(*source_path)) {
        plugin->observed_series_path = *source_path;
        return 0;
    }
    if (const char* env_data = std::getenv("ARISE_OBSERVATION_DATA_PATH");
        env_data != nullptr && *env_data != '\0' && std::filesystem::is_regular_file(env_data)) {
        plugin->observed_series_path = env_data;
        return 0;
    }
    const std::vector<std::filesystem::path> default_candidates = {
        "/var/lib/arise/data/timeseries_jena_climate_512x7.csv",
        "./tests/fixtures/timeseries_jena_climate_512x7.csv",
        "../tests/fixtures/timeseries_jena_climate_512x7.csv"
    };
    for (const auto& candidate : default_candidates) {
        if (std::filesystem::is_regular_file(candidate)) {
            plugin->observed_series_path = candidate.string();
            return 0;
        }
    }
    if (source_path) {
        plugin->observed_series_path = *source_path;
        return 0;
    }
    return -1;
}

int arise_plugin_start(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return plugin == nullptr ? -1 : 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    if (plugin == nullptr || out_metrics == nullptr) return 0;
    *out_metrics = new CMetricDef[4];
    (*out_metrics)[0] = {"forecast_latency_ms", 2, "ms"};
    (*out_metrics)[1] = {"forecasts_per_sec", 0, "forecasts/sec"};
    (*out_metrics)[2] = {"input_history_length", 3, "steps"};
    (*out_metrics)[3] = {"forecast_horizon", 3, "steps"};
    return 4;
}

void arise_plugin_free_metrics(CMetricDef* metrics) {
    delete[] metrics;
}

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

void arise_plugin_free_graph(CStateGraph* graph) {
    free_graph(graph);
}

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target,
                                  const CTelemetryMetric* metrics, size_t num_metrics) {
    (void)state;
    if (plugin == nullptr || target == nullptr || metrics == nullptr) return false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (metrics[i].key == nullptr || std::string(metrics[i].key) != "temp_cpu") continue;
        if (std::string(target) == "SHUTDOWN") return metrics[i].value >= 85.0;
        if (std::string(target) == "EMERGENCY") return metrics[i].value >= 80.0;
        if (std::string(target) == "REDUCE_INFERENCE_FREQUENCY") return metrics[i].value >= throttle_limits().throttle_c;
        return false;
    }
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target,
                                const CTelemetryMetric* metrics, size_t num_metrics) {
    if (plugin == nullptr || state == nullptr || target == nullptr || metrics == nullptr) return false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (metrics[i].key == nullptr || std::string(metrics[i].key) != "temp_cpu") continue;
        const std::string current_state(state);
        const std::string next_state(target);
        if (current_state == "EMERGENCY" && next_state == "REDUCE_INFERENCE_FREQUENCY") return metrics[i].value < 78.0;
        if (current_state == "REDUCE_INFERENCE_FREQUENCY" && next_state == "NOMINAL") return metrics[i].value < throttle_limits().recover_c;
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
        (std::strcmp(backend_name, "ONNX") != 0 && std::strcmp(backend_name, "onnx") != 0)) {
        return nullptr;
    }
    auto* backend = new TimeSeriesBackend();
    backend->owner = plugin;
    plugin->active_backend = backend;
    return reinterpret_cast<ARISEBackendHandle*>(backend);
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* timeseries_backend = reinterpret_cast<TimeSeriesBackend*>(backend);
    if (timeseries_backend != nullptr && timeseries_backend->owner != nullptr &&
        timeseries_backend->owner->active_backend == timeseries_backend) {
        timeseries_backend->owner->active_backend = nullptr;
    }
    delete timeseries_backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    const auto resolved = arise::backend::resolve_model_file(model_id, model_path);
    if (!resolved) return nullptr;
    auto* timeseries_backend = reinterpret_cast<TimeSeriesBackend*>(backend);
    auto loaded = timeseries_backend->engine.load_model(model_id, resolved.value());
    if (!loaded) return nullptr;
    auto handle = std::move(loaded.value());
    PatchTSTSchema schema;
    if (!inspect_patchtst_schema(handle.get(), &schema)) return nullptr;
    auto* raw_handle = handle.get();
    timeseries_backend->model_handles.emplace(raw_handle, std::move(handle));
    timeseries_backend->resolved_model_paths.emplace(raw_handle, resolved.value());
    timeseries_backend->model_schemas.emplace(raw_handle, std::move(schema));
    return reinterpret_cast<ARISEModelHandle*>(raw_handle);
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return;
    auto* timeseries_backend = reinterpret_cast<TimeSeriesBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    timeseries_backend->model_schemas.erase(handle);
    timeseries_backend->resolved_model_paths.erase(handle);
    timeseries_backend->model_handles.erase(handle);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || inputs == nullptr || outputs == nullptr || num_inputs != 1 || num_outputs == 0 ||
        inputs[0].name == nullptr || std::string(inputs[0].name) != "past_values" || inputs[0].shape == nullptr ||
        inputs[0].num_dims != kInputShape.size() || inputs[0].data_type != kCAbiFloat32 || inputs[0].data == nullptr) {
        return -1;
    }
    for (size_t dimension = 0; dimension < kInputShape.size(); ++dimension) {
        if (inputs[0].shape[dimension] != kInputShape[dimension]) return -1;
    }
    const size_t input_bytes = static_cast<size_t>(kBatchSize * kHistoryLength * kChannelCount) * sizeof(float);
    if (inputs[0].data_size != input_bytes) return -1;

    auto* timeseries_backend = reinterpret_cast<TimeSeriesBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    const auto schema = timeseries_backend->model_schemas.find(handle);
    if (schema == timeseries_backend->model_schemas.end() || !timeseries_backend->model_handles.contains(handle)) return -1;
    if (!reserve_inference_slot(timeseries_backend)) return kRateLimited;

    arise::backend::Tensor input_tensor;
    input_tensor.name = schema->second.input_name;
    input_tensor.shape.assign(kInputShape.begin(), kInputShape.end());
    input_tensor.data_type = arise::backend::DataType::Float32;
    input_tensor.data = std::span<uint8_t>(static_cast<uint8_t*>(inputs[0].data), inputs[0].data_size);

    arise::backend::InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {input_tensor};
    auto submitted = timeseries_backend->engine.submit(std::move(request));
    if (!submitted) return -1;
    auto completed = timeseries_backend->engine.wait(submitted.value(), std::chrono::seconds(30));
    if (!completed || completed.value().status != arise::backend::InferenceStatus::Completed ||
        completed.value().outputs.size() != 1) {
        return -1;
    }
    const auto& forecast = completed.value().outputs.front();
    const size_t output_bytes = static_cast<size_t>(kBatchSize * kForecastHorizon * kChannelCount) * sizeof(float);
    if (forecast.name != schema->second.output_name || forecast.data_type != arise::backend::DataType::Float32 ||
        forecast.shape != std::vector<int64_t>(kOutputShape.begin(), kOutputShape.end()) || forecast.data.size_bytes() != output_bytes) {
        return -1;
    }
    if (outputs[0].data != nullptr && outputs[0].data_size < output_bytes) return -1;
    if (outputs[0].data == nullptr) {
        outputs[0].data = std::malloc(output_bytes);
        if (outputs[0].data == nullptr) return -1;
    }
    std::memcpy(outputs[0].data, forecast.data.data(), output_bytes);
    outputs[0].name = "prediction_outputs";
    // This schema is immutable for the loaded PatchTST contract and has static
    // storage; unlike data, callers must not free the borrowed shape pointer.
    outputs[0].shape = kOutputShape.data();
    outputs[0].num_dims = kOutputShape.size();
    outputs[0].data_type = kCAbiFloat32;
    outputs[0].data_size = output_bytes;
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return 0U;
    auto* timeseries_backend = reinterpret_cast<TimeSeriesBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    return timeseries_backend->model_schemas.contains(handle) ? 1U : 0U;
}

void arise_plugin_free_output(void* output) {
    std::free(output);
}

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    if (plugin == nullptr || model_id == nullptr || *model_id == '\0' || out_inputs == nullptr) return -1;
    *out_inputs = {};
    std::vector<float> observed_values;
    if (!read_observed_series(plugin->observed_series_path, &observed_values)) return -1;

    auto* tensors = static_cast<CTensor*>(std::calloc(1, sizeof(CTensor)));
    auto* shape = static_cast<int64_t*>(std::malloc(kInputShape.size() * sizeof(int64_t)));
    auto* data = std::malloc(observed_values.size() * sizeof(float));
    if (tensors == nullptr || shape == nullptr || data == nullptr) {
        std::free(tensors);
        std::free(shape);
        std::free(data);
        return -1;
    }
    std::memcpy(shape, kInputShape.data(), kInputShape.size() * sizeof(int64_t));
    std::memcpy(data, observed_values.data(), observed_values.size() * sizeof(float));
    tensors[0] = {"past_values", shape, kInputShape.size(), kCAbiFloat32, data,
                  observed_values.size() * sizeof(float)};
    out_inputs->tensors = tensors;
    out_inputs->num_tensors = 1;
    return 0;
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    if (inputs == nullptr) return;
    for (size_t index = 0; index < inputs->num_tensors; ++index) {
        std::free(const_cast<int64_t*>(inputs->tensors[index].shape));
        std::free(inputs->tensors[index].data);
    }
    std::free(inputs->tensors);
    *inputs = {};
}

} // extern "C"
