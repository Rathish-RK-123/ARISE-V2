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

// Lifecycle. configure() is the passive ARMED phase: it may validate and
// retain configuration, but must not open cameras, microphones, sockets, or
// other workload devices, load model weights, calibrate, or execute inference.
// start() is the explicit ACTIVE phase and is the first lifecycle operation
// allowed to acquire such resources.
int arise_plugin_initialize(ARISEPluginHandle* plugin);
int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config_json);
int arise_plugin_start(ARISEPluginHandle* plugin);
int arise_plugin_pause(ARISEPluginHandle* plugin);
int arise_plugin_resume(ARISEPluginHandle* plugin);
int arise_plugin_stop(ARISEPluginHandle* plugin);
int arise_plugin_shutdown(ARISEPluginHandle* plugin);

// Optional resource-ownership extension. These symbols are resolved
// dynamically, so API-v2/ABI-v1 plugins that predate them remain loadable.
// Hardware-backed plugins must make acquire() idempotently obtain only their
// external device resources, and release() idempotently close them. start()
// and stop() remain the execution lifecycle operations. Runtimes call the
// optional hooks around start()/stop() when present, giving a generic and
// testable ownership boundary without changing the stable handle ABI.
int arise_plugin_acquire(ARISEPluginHandle* plugin);
int arise_plugin_release(ARISEPluginHandle* plugin);

// Optional health probe (resolved dynamically; older plugins lack it):
// 1 healthy, 0 unhealthy, negative unknown. Must not acquire anything.
// A plugin whose manifest capabilities contain "no_auto_restart" is monitored
// but never stopped and restarted by recovery.
int arise_plugin_health_check(ARISEPluginHandle* plugin);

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

// Optional output-arity extension. A backend that can execute through the
// generic C++ bridge must return the exact number of CTensor descriptors it
// will populate for this loaded model. The symbol is resolved dynamically so
// existing API-v2/ABI-v1 plugins remain loadable; a plugin without it cannot
// be inferred through the unambiguous multi-output bridge.
size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend,
                                             ARISEModelHandle* model);

void arise_plugin_free_output(void* ptr);

// Optional workload-input extension. These symbols are looked up dynamically
// by newer runtimes; their absence keeps existing API-v2/ABI-v1 plugins fully
// loadable. A successful producer call transfers every CTensor buffer and
// shape allocation to arise_plugin_free_workload_inputs().
typedef struct {
    CTensor* tensors;
    size_t num_tensors;
} CWorkloadInputs;

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin,
                                        const char* model_id,
                                        CWorkloadInputs* out_inputs);
void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs);

#ifdef __cplusplus
}
#endif
