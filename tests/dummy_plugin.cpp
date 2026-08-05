#include "arise/wal/plugin_abi.h"

#ifdef __cplusplus
extern "C" {
#endif

static ARISEPluginManifest g_manifest = {
    "DummyPlugin",
    "00000000-0000-0000-0000-000000000001",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "DummyWorkload",
    "MockBackend",
    "MockCapabilities",
    "1.0",
    "Test Author"
};

struct ARISEPluginHandle {
    bool initialized;
};

const ARISEPluginManifest* arise_plugin_manifest(void) {
    return &g_manifest;
}

ARISEPluginHandle* arise_plugin_create(void) {
    return new ARISEPluginHandle{false};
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

size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics) { *out_metrics = nullptr; return 0; }
void arise_plugin_free_metrics(CMetricDef* metrics) {}
CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin) { return nullptr; }
void arise_plugin_free_graph(CStateGraph* graph) {}
bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target, const CTelemetryMetric* metrics, size_t num_metrics) { return false; }
bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target, const CTelemetryMetric* metrics, size_t num_metrics) { return false; }
CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin) { return nullptr; }
void arise_plugin_free_resources(CResourceProfile* profile) {}
void arise_plugin_run_calibration(ARISEPluginHandle* plugin) {}
void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const void* payload, size_t payload_size) {}
size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys) { *out_keys = nullptr; return 0; }
void arise_plugin_free_telemetry_keys(const char** keys) {}
size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints) { *out_hints = nullptr; return 0; }
void arise_plugin_free_qos_hints(CQoSHint* hints) {}
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) { return nullptr; }
void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {}
ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) { return nullptr; }
void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {}
int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) { return 1; }

#ifdef __cplusplus
}
#endif
