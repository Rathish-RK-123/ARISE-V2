#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#ifdef HAS_ONNX
#include "arise/backend/onnx_engine.hpp"
#endif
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
    "ComputerVision Reference Plugin",
    "409f58ca-52c6-43b9-a292-628d052a5105",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "ComputerVision",
    "ONNX",
    "Metrics,StateGraph,Backend,Calibration",
    "6.0",
    "ARISE Team"
};

struct ARISEPluginHandle {
    bool initialized = false;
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

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json) { return 0; }
int arise_plugin_start(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_pause(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_resume(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return 0; }
int arise_plugin_shutdown(ARISEPluginHandle* plugin) { return 0; }

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) {
    *out_metrics = new CMetricDef[2];
    (*out_metrics)[0] = {"fps", 0, "frames/sec"};
    (*out_metrics)[1] = {"mAP50", 1, "score"};
    return 2;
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
    graph->nodes[0].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[0].escalations[3] = {"LIGHT_MODEL", 0};
    graph->nodes[0].escalations[4] = {"MODEL_ADAPTED", 0};

    make_node(graph->nodes[1], "MODEL_ADAPTED", 4, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[1].escalations[3] = {"LIGHT_MODEL", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "LIGHT_MODEL", 3, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[2].escalations[2] = {"RATE_REDUCED", 0};
    graph->nodes[2].recoveries[0] = {"MODEL_ADAPTED", 10};

    make_node(graph->nodes[3], "RATE_REDUCED", 2, 1);
    graph->nodes[3].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[3].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[3].recoveries[0] = {"LIGHT_MODEL", 20};

    make_node(graph->nodes[4], "EMERGENCY", 1, 1);
    graph->nodes[4].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[4].recoveries[0] = {"RATE_REDUCED", 45};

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
    if (target == "RATE_REDUCED") return t >= 77.0;
    if (target == "LIGHT_MODEL") return t >= 74.0;
    if (target == "MODEL_ADAPTED") return t >= 70.0;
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

    if (state == "MODEL_ADAPTED" && target == "NOMINAL") return t < 65.0;
    if (state == "LIGHT_MODEL" && target == "MODEL_ADAPTED") return t < 70.0;
    if (state == "RATE_REDUCED" && target == "LIGHT_MODEL") return t < 74.0;
    if (state == "EMERGENCY" && target == "RATE_REDUCED") return t < 77.0;
    return false;
}

CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin) {
    CResourceProfile* p = new CResourceProfile();
    p->expected_memory_bytes = 150 * 1024 * 1024;
    p->expected_storage_bytes = 50 * 1024 * 1024;
    p->num_compute_units = 1;
    p->compute_units = new const char*[1];
    p->compute_units[0] = "CPU";
    return p;
}

void arise_plugin_free_resources(CResourceProfile* profile) {
    if (profile) {
        delete[] profile->compute_units;
        delete profile;
    }
}

void arise_plugin_run_calibration(ARISEPluginHandle* plugin) {}
void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload) {
    if (!plugin || !action_name || !payload) return;
    
    std::cout << "[CV_PLUGIN] Action received: " << action_name << "\n";
    std::cout << "[CV_PLUGIN] Type: " << payload->type << "\n";
    
    if (payload->type == ARISE_ACTION_MODEL_SWITCH) {
        if (payload->data.model_switch.model_id) {
            std::string m(payload->data.model_switch.model_id, payload->data.model_switch.model_id_len);
            std::cout << "[CV_PLUGIN] ModelID: " << m << "\n";
        }
    } else if (payload->type == ARISE_ACTION_RATE_CHANGE) {
        std::cout << "[CV_PLUGIN] Rate: " << payload->data.rate_change.target_rate << "\n";
    } else if (payload->type == ARISE_ACTION_QUALITY_SCALE) {
        std::cout << "[CV_PLUGIN] Scale: " << payload->data.quality_scale.scale << "\n";
    } else if (payload->type == ARISE_ACTION_GENERIC_KV) {
        if (payload->data.generic_kv.key && payload->data.generic_kv.value) {
            std::string k(payload->data.generic_kv.key, payload->data.generic_kv.key_len);
            std::string v(payload->data.generic_kv.value, payload->data.generic_kv.value_len);
            std::cout << "[CV_PLUGIN] Key: " << k << " Val: " << v << "\n";
        }
    }
    std::cout.flush();
}

size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys) {
    *out_keys = new const char*[2];
    (*out_keys)[0] = "temp_cpu";
    (*out_keys)[1] = "power_total";
    return 2;
}

void arise_plugin_free_telemetry_keys(const char** keys) { delete[] keys; }

size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints) {
    *out_hints = new CQoSHint[1];
    (*out_hints)[0] = {"target_fps", "30"};
    return 1;
}

void arise_plugin_free_qos_hints(CQoSHint* hints) { delete[] hints; }

// Backend implementation
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (std::string(backend_name) == "ONNX") {
#ifdef HAS_ONNX
        return reinterpret_cast<ARISEBackendHandle*>(new arise::backend::ONNXEngine());
#endif
    }
    return nullptr;
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
#ifdef HAS_ONNX
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    delete eng;
#endif
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
#ifdef HAS_ONNX
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    auto res = eng->load_model(model_id, model_path);
    if (!res) return nullptr;
    return reinterpret_cast<ARISEModelHandle*>(res.value().release());
#else
    return nullptr;
#endif
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    auto* mh = reinterpret_cast<arise::backend::IModelHandle*>(model);
    delete mh;
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, 
                               const CTensor* inputs, size_t num_inputs,
                               CTensor* outputs, size_t num_outputs) {
#ifdef HAS_ONNX
    auto* eng = reinterpret_cast<arise::backend::ONNXEngine*>(backend);
    auto* mh = reinterpret_cast<arise::backend::IModelHandle*>(model);

    std::vector<arise::backend::Tensor> cpp_inputs;
    for (size_t i = 0; i < num_inputs; ++i) {
        std::vector<int64_t> shape(inputs[i].shape, inputs[i].shape + inputs[i].num_dims);
        cpp_inputs.push_back({inputs[i].name, shape, static_cast<arise::backend::DataType>(inputs[i].data_type), 
                              std::span<uint8_t>(reinterpret_cast<uint8_t*>(inputs[i].data), inputs[i].data_size)});
    }

    std::vector<arise::backend::Tensor> cpp_outputs;
    for (size_t i = 0; i < num_outputs; ++i) {
        std::vector<int64_t> shape(outputs[i].shape, outputs[i].shape + outputs[i].num_dims);
        cpp_outputs.push_back({outputs[i].name, shape, static_cast<arise::backend::DataType>(outputs[i].data_type), 
                               std::span<uint8_t>(reinterpret_cast<uint8_t*>(outputs[i].data), outputs[i].data_size)});
    }

    auto res = eng->infer(mh, cpp_inputs, cpp_outputs);
    return res ? 0 : 1;
#else
    return 1;
#endif
}

#ifdef __cplusplus
}
#endif
