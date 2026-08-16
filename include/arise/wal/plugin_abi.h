#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ARISE_PLUGIN_API_VERSION 2
#define ARISE_PLUGIN_ABI_VERSION 1

typedef struct ARISEPluginHandle ARISEPluginHandle;
typedef struct ARISEBackendHandle ARISEBackendHandle;
typedef struct ARISEModelHandle ARISEModelHandle;

typedef struct {
    const char* plugin_name;
    const char* plugin_uuid;
    const char* plugin_version;
    int plugin_abi_version;
    int plugin_api_version;
    const char* supported_workload_type;
    const char* supported_backends;
    const char* capabilities;
    const char* min_arise_version;
    const char* author;
} ARISEPluginManifest;

typedef struct {
    const char* key;
    double value;
} CTelemetryMetric;

typedef struct {
    const char* target_state;
    int dwell_time_s;
} CStateTransition;

typedef struct {
    const char* name;
    CStateTransition* escalations;
    size_t num_escalations;
    CStateTransition* recoveries;
    size_t num_recoveries;
} CStateNode;

typedef struct {
    const char* initial_state;
    CStateNode* nodes;
    size_t num_nodes;
} CStateGraph;

typedef struct {
    const char* name;
    int type; // 0=Rate, 1=Quality, 2=Latency, 3=Custom
    const char* unit;
} CMetricDef;

typedef struct {
    size_t expected_memory_bytes;
    size_t expected_storage_bytes;
    const char** compute_units;
    size_t num_compute_units;
} CResourceProfile;

typedef struct {
    const char* key;
    const char* value;
} CQoSHint;

typedef struct {
    const char* name;
    const int64_t* shape;
    size_t num_dims;
    // Numeric values follow arise::backend::DataType. UTF8 is an ABI-level
    // transport type for text-oriented plugins.
    int data_type; // 0=Float32, 1=Int8, 2=UInt8, 3=Int32, 4=Int64, 5=UTF8
    void* data;
    size_t data_size;
} CTensor;

// Plugin Identity
const ARISEPluginManifest* arise_plugin_manifest(void);
ARISEPluginHandle* arise_plugin_create(void);
void arise_plugin_destroy(ARISEPluginHandle* plugin);

// Lifecycle
int arise_plugin_initialize(ARISEPluginHandle* plugin);
int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json);
int arise_plugin_start(ARISEPluginHandle* plugin);
int arise_plugin_pause(ARISEPluginHandle* plugin);
int arise_plugin_resume(ARISEPluginHandle* plugin);
int arise_plugin_stop(ARISEPluginHandle* plugin);
int arise_plugin_shutdown(ARISEPluginHandle* plugin);

// Contract: Graph & Metrics
size_t arise_plugin_get_metrics(ARISEPluginHandle* plugin, CMetricDef** out_metrics);
void arise_plugin_free_metrics(CMetricDef* metrics);

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle* plugin);
void arise_plugin_free_graph(CStateGraph* graph);

bool arise_plugin_eval_escalation(ARISEPluginHandle* plugin, const char* state, const char* target, const CTelemetryMetric* metrics, size_t num_metrics);
bool arise_plugin_eval_recovery(ARISEPluginHandle* plugin, const char* state, const char* target, const CTelemetryMetric* metrics, size_t num_metrics);

CResourceProfile* arise_plugin_get_resources(ARISEPluginHandle* plugin);
void arise_plugin_free_resources(CResourceProfile* profile);

typedef struct {
    double latency_ms;
} CCalibrationSample;

void arise_plugin_run_calibration_harness(ARISEPluginHandle* plugin, const char* model_id, size_t sample_count, CCalibrationSample* out_buffer);

typedef enum {
    ARISE_ACTION_MODEL_SWITCH = 0,
    ARISE_ACTION_RATE_CHANGE = 1,
    ARISE_ACTION_QUALITY_SCALE = 2,
    ARISE_ACTION_GENERIC_KV = 3
} CActionType;

typedef struct {
    CActionType type;
    union {
        struct {
            const char* model_id;
            size_t model_id_len;
        } model_switch;
        struct {
            float target_rate;
        } rate_change;
        struct {
            float scale;
        } quality_scale;
        struct {
            const char* key;
            size_t key_len;
            const char* value;
            size_t value_len;
        } generic_kv;
    } data;
} CActionPayload;

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload* payload);

// Contract: Extensibility
size_t arise_plugin_get_telemetry_keys(ARISEPluginHandle* plugin, const char*** out_keys);
void arise_plugin_free_telemetry_keys(const char** keys);

size_t arise_plugin_get_default_qos_hints(ARISEPluginHandle* plugin, CQoSHint** out_hints);
void arise_plugin_free_qos_hints(CQoSHint* hints);

// Backend Factory
ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name);
void arise_plugin_destroy_backend(ARISEBackendHandle* backend);

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path);
void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model);

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, 
                               const CTensor* inputs, size_t num_inputs,
                               CTensor* outputs, size_t num_outputs);

void arise_plugin_free_output(void* ptr);

#ifdef __cplusplus
}
#endif
