#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/espeak_engine.hpp"
#include "arise/wal/input_provider_utils.hpp"
#include <span>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <iostream>

#ifdef __cplusplus
extern "C" {
#endif

static ARISEPluginManifest g_manifest = {
    "TextToSpeech Reference Plugin",
    "f127b82c-429a-419b-a25e-3991823901bc",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "TextToSpeech",
    "eSpeakNG",
    "Metrics,StateGraph,Backend,Calibration,WorkloadInput",
    "6.0",
    "ARISE Team"
};

struct ARISEPluginHandle {
    bool initialized = false;
    arise::backend::ESpeakEngine* active_engine{nullptr};
    std::string text;
};

struct TTSBackend {
    arise::backend::ESpeakEngine engine;
    ARISEPluginHandle* owner{nullptr};
};

const ARISEPluginManifest* arise_plugin_manifest(void) {
    return &g_manifest;
}

ARISEPluginHandle* arise_plugin_create(void) {
    return new ARISEPluginHandle();
}

void arise_plugin_destroy(ARISEPluginHandle* plugin) {
    delete plugin;
}

int arise_plugin_initialize(ARISEPluginHandle* plugin) {
    if (plugin) plugin->initialized = true;
    return 0;
}

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) {
    if (plugin == nullptr) return -1;
    const auto configured = arise::wal::input_detail::json_string_field(config_json, "text");
    const char* environment = std::getenv("ARISE_TTS_TEXT");
    const std::string text = configured ? *configured : (environment != nullptr ? environment : "");
    if (text.empty()) return -1;
    plugin->text = text;
    return 0;
}
int arise_plugin_start(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    *out_metrics = new CMetricDef[3];
    (*out_metrics)[0] = {"mos_proxy", 1, "score"};
    (*out_metrics)[1] = {"chars_per_sec", 0, "char/sec"};
    (*out_metrics)[2] = {"latency_ms", 2, "ms"};
    return 3;
}

void arise_plugin_free_metrics(CMetricDef* metrics) {
    delete[] metrics;
}

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    CStateGraph* graph = new CStateGraph();
    graph->initial_state = "NOMINAL";
    graph->num_nodes = 4;
    graph->nodes = new CStateNode[4];

    auto make_node = [](CStateNode& n, const char* name, int num_esc, int num_rec) {
        n.name = name;
        n.num_escalations = num_esc;
        n.escalations = num_esc ? new CStateTransition[num_esc] : nullptr;
        n.num_recoveries = num_rec;
        n.recoveries = num_rec ? new CStateTransition[num_rec] : nullptr;
    };

    make_node(graph->nodes[0], "NOMINAL", 3, 0);
    graph->nodes[0].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[0].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[0].escalations[2] = {"INCREASE_SPEECH_RATE", 0};

    make_node(graph->nodes[1], "INCREASE_SPEECH_RATE", 2, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "EMERGENCY", 1, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].recoveries[0] = {"INCREASE_SPEECH_RATE", 45};

    make_node(graph->nodes[3], "SHUTDOWN", 0, 0);

    return graph;
}

void arise_plugin_free_graph(CStateGraph* graph) {
    if (!graph) return;
    for (size_t i = 0; i < graph->num_nodes; ++i) {
        delete[] graph->nodes[i].escalations;
        delete[] graph->nodes[i].recoveries;
    }
    delete[] graph->nodes;
    delete graph;
}

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state_c, const char* target_c, const CTelemetryMetric* metrics, size_t num_metrics) {
    std::string target(target_c);
    double t = 0.0;
    bool found_t = false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (std::string(metrics[i].key) == "temp_cpu") {
            t = metrics[i].value;
            found_t = true;
            break;
        }
    }
    if (!found_t) return false;

    if (target == "SHUTDOWN") return t >= 85.0;
    if (target == "EMERGENCY") return t >= 80.0;
    if (target == "INCREASE_SPEECH_RATE") return t >= 70.0;
    return false;
}

bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state_c, const char* target_c, const CTelemetryMetric* metrics, size_t num_metrics) {
    std::string state(state_c);
    std::string target(target_c);
    double t = 0.0;
    bool found_t = false;
    for (size_t i = 0; i < num_metrics; ++i) {
        if (std::string(metrics[i].key) == "temp_cpu") {
            t = metrics[i].value;
            found_t = true;
            break;
        }
    }
    if (!found_t) return false;

    if (state == "EMERGENCY" && target == "INCREASE_SPEECH_RATE") return t < 78.0;
    if (state == "INCREASE_SPEECH_RATE" && target == "NOMINAL") return t < 68.0;
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (plugin == nullptr || plugin->active_engine == nullptr || action_name == nullptr) return;
    const std::string action(action_name);
    if (action == "INCREASE_SPEECH_RATE") {
        (void)plugin->active_engine->set_speech_rate(320);
    } else if (action == "RESTORE_NOMINAL" || action == "NOMINAL") {
        (void)plugin->active_engine->set_speech_rate(175);
    } else if (action == "rate_change" && payload != nullptr && payload->type == ARISE_ACTION_RATE_CHANGE) {
        (void)plugin->active_engine->set_speech_rate(static_cast<int>(payload->data.rate_change.target_rate));
    }
}

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (backend_name == nullptr || (std::strcmp(backend_name, "eSpeakNG") != 0 && std::strcmp(backend_name, "espeak-ng") != 0)) return nullptr;
    auto* backend = new TTSBackend();
    backend->owner = plugin;
    if (plugin != nullptr) plugin->active_engine = &backend->engine;
    return reinterpret_cast<ARISEBackendHandle*>(backend);
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* tts_backend = reinterpret_cast<TTSBackend*>(backend);
    if (tts_backend != nullptr && tts_backend->owner != nullptr && tts_backend->owner->active_engine == &tts_backend->engine) {
        tts_backend->owner->active_engine = nullptr;
    }
    delete tts_backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    auto result = reinterpret_cast<TTSBackend*>(backend)->engine.load_model(model_id, model_path);
    return result ? reinterpret_cast<ARISEModelHandle*>(result.value().release()) : nullptr;
}

void arise_plugin_backend_unload_model(ARISEBackendHandle*, ARISEModelHandle* model) {
    delete reinterpret_cast<arise::backend::ESpeakModelHandle*>(model);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || inputs == nullptr || num_inputs != 1 || outputs == nullptr || num_outputs == 0 ||
        inputs[0].data == nullptr || inputs[0].data_size == 0 || inputs[0].data_type != 2) return -1;
    arise::backend::Tensor input;
    input.name = inputs[0].name ? inputs[0].name : "text_utf8";
    input.data_type = arise::backend::DataType::UInt8;
    input.data = std::span<uint8_t>(static_cast<uint8_t*>(inputs[0].data), inputs[0].data_size);
    arise::backend::InferenceRequest request;
    request.model_handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    request.model_id = request.model_handle->get_id();
    request.inputs = {input};
    auto* engine = &reinterpret_cast<TTSBackend*>(backend)->engine;
    auto submitted = engine->submit(std::move(request));
    if (!submitted) return -1;
    auto completed = engine->wait(submitted.value(), std::chrono::seconds(30));
    if (!completed || completed.value().status != arise::backend::InferenceStatus::Completed || completed.value().outputs.empty()) return -1;
    const auto& pcm = completed.value().outputs.front();
    const size_t bytes = pcm.data.size_bytes();
    if (outputs[0].data != nullptr && outputs[0].data_size >= bytes) {
        std::memcpy(outputs[0].data, pcm.data.data(), bytes);
    } else {
        void* allocated = std::malloc(bytes);
        if (allocated == nullptr) return -1;
        std::memcpy(allocated, pcm.data.data(), bytes);
        outputs[0].data = allocated;
    }
    outputs[0].data_size = bytes;
    outputs[0].data_type = 0;
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    return backend != nullptr && model != nullptr ? 1U : 0U;
}

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || plugin->text.empty()) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "text_utf8", 2, {1, static_cast<int64_t>(plugin->text.size())},
        plugin->text.data(), plugin->text.size());
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

#ifdef __cplusplus
}
#endif
