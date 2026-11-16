#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/whisper_engine.hpp"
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
    "SpeechRecognition Reference Plugin",
    "9081a17b-8910-4e12-b7e1-8840a1b65e99",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "SpeechRecognition",
    "Whisper",
    "Metrics,StateGraph,Backend,Calibration,WorkloadInput",
    "6.0",
    "ARISE Team"
};

struct ARISEPluginHandle {
    bool initialized = false;
    arise::backend::WhisperEngine* active_engine{nullptr};
    std::string audio_path;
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
    const auto source = arise::wal::input_detail::configured_existing_file(
        config_json, "audio_path", "ARISE_ASR_AUDIO_PATH",
        {"/var/lib/arise/data/sample_audio.wav", "./tests/fixtures/sample_audio.wav", "../tests/fixtures/sample_audio.wav"});
    if (!source) return -1;
    plugin->audio_path = *source;
    return 0;
}
int arise_plugin_start(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    *out_metrics = new CMetricDef[3];
    (*out_metrics)[0] = {"wer_inverse", 1, "score"};
    (*out_metrics)[1] = {"rtf", 0, "realtime-factor"};
    (*out_metrics)[2] = {"latency_ms", 2, "ms"};
    return 3;
}

void arise_plugin_free_metrics(CMetricDef* metrics) {
    delete[] metrics;
}

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) {
    CStateGraph* graph = new CStateGraph();
    graph->initial_state = "NOMINAL";
    graph->num_nodes = 6;
    graph->nodes = new CStateNode[6];

    auto make_node = [](CStateNode& n, const char* name, int num_esc, int num_rec) {
        n.name = name;
        n.num_escalations = num_esc;
        n.escalations = num_esc ? new CStateTransition[num_esc] : nullptr;
        n.num_recoveries = num_rec;
        n.recoveries = num_rec ? new CStateTransition[num_rec] : nullptr;
    };

    make_node(graph->nodes[0], "NOMINAL", 5, 0);
    graph->nodes[0].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[0].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[0].escalations[2] = {"INCREASE_CHUNK_LENGTH", 0};
    graph->nodes[0].escalations[3] = {"REDUCE_BEAM_WIDTH", 0};
    graph->nodes[0].escalations[4] = {"SWITCH_MODEL_SIZE", 0};

    make_node(graph->nodes[1], "SWITCH_MODEL_SIZE", 4, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].escalations[2] = {"INCREASE_CHUNK_LENGTH", 0};
    graph->nodes[1].escalations[3] = {"REDUCE_BEAM_WIDTH", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "REDUCE_BEAM_WIDTH", 3, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[2].escalations[2] = {"INCREASE_CHUNK_LENGTH", 0};
    graph->nodes[2].recoveries[0] = {"SWITCH_MODEL_SIZE", 10};

    make_node(graph->nodes[3], "INCREASE_CHUNK_LENGTH", 2, 1);
    graph->nodes[3].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[3].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[3].recoveries[0] = {"REDUCE_BEAM_WIDTH", 20};

    make_node(graph->nodes[4], "EMERGENCY", 1, 1);
    graph->nodes[4].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[4].recoveries[0] = {"INCREASE_CHUNK_LENGTH", 45};

    make_node(graph->nodes[5], "SHUTDOWN", 0, 0);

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
    if (target == "INCREASE_CHUNK_LENGTH") return t >= 77.0;
    if (target == "REDUCE_BEAM_WIDTH") return t >= 74.0;
    if (target == "SWITCH_MODEL_SIZE") return t >= 70.0;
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

    if (state == "EMERGENCY" && target == "INCREASE_CHUNK_LENGTH") return t < 78.0;
    if (state == "INCREASE_CHUNK_LENGTH" && target == "REDUCE_BEAM_WIDTH") return t < 75.0;
    if (state == "REDUCE_BEAM_WIDTH" && target == "SWITCH_MODEL_SIZE") return t < 72.0;
    if (state == "SWITCH_MODEL_SIZE" && target == "NOMINAL") return t < 68.0;
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (!plugin || !plugin->active_engine || !action_name) return;
    std::string act(action_name);
    if (act == "REDUCE_BEAM_WIDTH") {
        plugin->active_engine->set_default_beam_size(2);
    } else if (act == "INCREASE_CHUNK_LENGTH") {
        /*
         * whisper.cpp v1.7.1 uses duration_ms to bound decoding's seek range, but
         * still pads mel generation by WHISPER_CHUNK_SIZE and builds a fixed
         * audio-context encoder input.  This action is therefore an audio-window
         * control; it is not advertised as an encoder-compute reduction.  Model
         * switching and beam-width reduction are the compute degradation levers.
         */
        plugin->active_engine->set_default_chunk_duration(5000);
    } else if (act == "SWITCH_MODEL_SIZE") {
        plugin->active_engine->switch_model_safe("ggml-tiny", "");
    } else if (act == "EMERGENCY") {
        plugin->active_engine->set_emergency_mode(true);
    } else if (act == "RECOVER_BEAM_WIDTH") {
        plugin->active_engine->set_default_beam_size(5);
    } else if (act == "RECOVER_CHUNK_LENGTH") {
        plugin->active_engine->set_default_chunk_duration(0);
    } else if (act == "CLEAR_EMERGENCY") {
        plugin->active_engine->set_emergency_mode(false);
    } else if (act == "RESTORE_NOMINAL") {
        plugin->active_engine->set_default_beam_size(5);
        plugin->active_engine->set_default_chunk_duration(0);
        plugin->active_engine->set_emergency_mode(false);
    }
}

// C-ABI Backend Factory Implementation
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (!backend_name) return nullptr;
    std::string bname(backend_name);
    if (bname == "Whisper" || bname == "whisper") {
        auto* engine = new arise::backend::WhisperEngine();
        if (plugin) {
            plugin->active_engine = engine;
        }
        return reinterpret_cast<ARISEBackendHandle*>(engine);
    }
    return nullptr;
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    if (backend) {
        delete reinterpret_cast<arise::backend::WhisperEngine*>(backend);
    }
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (!backend || !model_id || !model_path) return nullptr;
    auto* engine = reinterpret_cast<arise::backend::WhisperEngine*>(backend);
    auto res = engine->load_model(model_id, model_path);
    if (!res) return nullptr;
    return reinterpret_cast<ARISEModelHandle*>(res.value().release());
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (model) {
        delete reinterpret_cast<arise::backend::WhisperModelHandle*>(model);
    }
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (!backend || !model) return -1;
    auto* engine = reinterpret_cast<arise::backend::WhisperEngine*>(backend);
    arise::backend::InferenceRequest req;
    req.model_handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    if (req.model_handle) {
        req.model_id = req.model_handle->get_id();
    }
    for (size_t i = 0; i < num_inputs; ++i) {
        arise::backend::Tensor t;
        t.name = inputs[i].name ? inputs[i].name : "input";
        if (inputs[i].shape && inputs[i].num_dims > 0) {
            t.shape.assign(inputs[i].shape, inputs[i].shape + inputs[i].num_dims);
        }
        t.data_type = static_cast<arise::backend::DataType>(inputs[i].data_type);
        t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(inputs[i].data), inputs[i].data_size);
        req.inputs.push_back(t);
    }
    auto sub_res = engine->submit(req);
    if (!sub_res) return -1;
    auto wait_res = engine->wait(sub_res.value(), std::chrono::seconds(60));
    if (!wait_res || wait_res.value().status != arise::backend::InferenceStatus::Completed) return -1;

    const auto& res = wait_res.value();
    if (outputs && num_outputs > 0 && !res.outputs.empty()) {
        const auto& out_t = res.outputs[0];
        size_t n_bytes = out_t.data.size_bytes();
        if (outputs[0].data && outputs[0].data_size >= n_bytes) {
            std::memcpy(outputs[0].data, out_t.data.data(), n_bytes);
            outputs[0].data_size = n_bytes;
        } else {
            void* buf = std::malloc(n_bytes);
            if (buf) {
                std::memcpy(buf, out_t.data.data(), n_bytes);
                outputs[0].data = buf;
                outputs[0].data_size = n_bytes;
            }
        }
    }
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    return backend != nullptr && model != nullptr ? 1U : 0U;
}

void arise_plugin_free_output(void* ptr) {
    if (ptr) {
        std::free(ptr);
    }
}

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || plugin->audio_path.empty()) return -1;
    std::vector<uint8_t> wav_bytes;
    if (!arise::wal::input_detail::read_file_bytes(plugin->audio_path, &wav_bytes)) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "audio_wav", 2, {1, static_cast<int64_t>(wav_bytes.size())}, wav_bytes.data(), wav_bytes.size());
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

#ifdef __cplusplus
}
#endif
