#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/onnx_engine.hpp"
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
    graph->nodes[0].escalations[2] = {"SIMPLIFY_VOCODER", 0};
    graph->nodes[0].escalations[3] = {"LOWER_SAMPLE_RATE", 0};
    graph->nodes[0].escalations[4] = {"REDUCE_VOICE_MODEL_TIER", 0};

    make_node(graph->nodes[1], "REDUCE_VOICE_MODEL_TIER", 4, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].escalations[2] = {"SIMPLIFY_VOCODER", 0};
    graph->nodes[1].escalations[3] = {"LOWER_SAMPLE_RATE", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "LOWER_SAMPLE_RATE", 3, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[2].escalations[2] = {"SIMPLIFY_VOCODER", 0};
    graph->nodes[2].recoveries[0] = {"REDUCE_VOICE_MODEL_TIER", 10};

    make_node(graph->nodes[3], "SIMPLIFY_VOCODER", 2, 1);
    graph->nodes[3].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[3].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[3].recoveries[0] = {"LOWER_SAMPLE_RATE", 20};

    make_node(graph->nodes[4], "EMERGENCY", 1, 1);
    graph->nodes[4].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[4].recoveries[0] = {"SIMPLIFY_VOCODER", 45};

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
    if (target == "SIMPLIFY_VOCODER") return t >= 77.0;
    if (target == "LOWER_SAMPLE_RATE") return t >= 74.0;
    if (target == "REDUCE_VOICE_MODEL_TIER") return t >= 70.0;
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

    if (state == "EMERGENCY" && target == "SIMPLIFY_VOCODER") return t < 78.0;
    if (state == "SIMPLIFY_VOCODER" && target == "LOWER_SAMPLE_RATE") return t < 75.0;
    if (state == "LOWER_SAMPLE_RATE" && target == "REDUCE_VOICE_MODEL_TIER") return t < 72.0;
    if (state == "REDUCE_VOICE_MODEL_TIER" && target == "NOMINAL") return t < 68.0;
    return false;
}

#ifdef __cplusplus
}
#endif
