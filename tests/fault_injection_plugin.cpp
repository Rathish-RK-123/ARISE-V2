// TEST ONLY. A plugin that fails on demand, so that the real daemon can be
// driven through recovery. Every fault it produces is simulated. It is built
// into the tests directory and never installed.
//
// The file named by ARISE_FAULT_CONTROL holds one word:
//   ok | infer_fail | fail_until_restart | input_fail | start_fail | unhealthy | hang | crash | hard_hang
#include "arise/wal/plugin_abi.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

struct ARISEPluginHandle { int unused; };
struct ARISEBackendHandle { int id; };
struct ARISEModelHandle { int unused; };

namespace {
std::string mode() {
    const char* path = std::getenv("ARISE_FAULT_CONTROL");
    std::string word = "ok";
    if (path != nullptr) std::ifstream(path) >> word;
    return word;
}
const ARISEPluginManifest manifest{"fault-injection", "00000000-0000-0000-0000-00000000fa17", "1.0",
                                   ARISE_PLUGIN_ABI_VERSION, ARISE_PLUGIN_API_VERSION, "FaultInjection",
                                   "ONNX", "test-only", "0.1.0", "ARISE tests"};
} // namespace

extern "C" {
const ARISEPluginManifest* arise_plugin_manifest(void) { return &manifest; }
ARISEPluginHandle* arise_plugin_create(void) { return new ARISEPluginHandle{}; }
void arise_plugin_destroy(ARISEPluginHandle* plugin) { delete plugin; }
int arise_plugin_initialize(ARISEPluginHandle*) { return 0; }
int arise_plugin_configure(ARISEPluginHandle*, const char*) { return 0; }
int arise_plugin_start(ARISEPluginHandle*) { return mode() == "start_fail" ? -1 : 0; }
int arise_plugin_stop(ARISEPluginHandle*) { return 0; }
int arise_plugin_shutdown(ARISEPluginHandle*) { return 0; }
int arise_plugin_health_check(ARISEPluginHandle*) { return mode() == "unhealthy" ? 0 : 1; }

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle*) {
    static CStateNode node{"NOMINAL", nullptr, 0, nullptr, 0};
    return new CStateGraph{"NOMINAL", &node, 1};
}
void arise_plugin_free_graph(CStateGraph* graph) { delete graph; }
bool arise_plugin_eval_escalation(ARISEPluginHandle*, const char*, const char*, const CTelemetryMetric*, size_t) { return false; }
bool arise_plugin_eval_recovery(ARISEPluginHandle*, const char*, const char*, const CTelemetryMetric*, size_t) { return false; }

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle*, const char*) {
    static int created = 0;
    return new ARISEBackendHandle{++created};
}
void arise_plugin_destroy_backend(ARISEBackendHandle* backend) { delete backend; }
ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle*, const char*, const char*) { return new ARISEModelHandle{}; }
void arise_plugin_backend_unload_model(ARISEBackendHandle*, ARISEModelHandle* model) { delete model; }
size_t arise_plugin_backend_get_output_count(ARISEBackendHandle*, ARISEModelHandle*) { return 1; }
int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle*, const CTensor*, size_t, CTensor*, size_t) {
    const auto current = mode();
    if (current == "crash") std::abort();  // takes the whole process down
    if (current == "hard_hang") {          // ignores the control file: only a kill ends it
        for (;;) std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    if (current == "hang") {
        while (mode() == "hang") std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    // "fail_until_restart" breaks the backend that first sees it, for good;
    // only a replacement backend works.
    static int broken_id = 0;
    if (current == "fail_until_restart" && broken_id == 0) broken_id = backend->id;
    return current == "infer_fail" || backend->id == broken_id ? -1 : 0;
}
void arise_plugin_free_output(void*) {}

int arise_plugin_create_workload_inputs(ARISEPluginHandle*, const char*, CWorkloadInputs* out) {
    if (mode() == "input_fail") return -1;
    auto* shape = new int64_t[1]{1};
    auto* value = new float[1]{0.0F};
    out->tensors = new CTensor[1]{{"x", shape, 1, 0, value, sizeof(float)}};
    out->num_tensors = 1;
    return 0;
}
void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    for (size_t i = 0; i < inputs->num_tensors; ++i) {
        delete[] const_cast<int64_t*>(inputs->tensors[i].shape);
        delete[] static_cast<float*>(inputs->tensors[i].data);
    }
    delete[] inputs->tensors;
    inputs->tensors = nullptr;
    inputs->num_tensors = 0;
}
} // extern "C"
