#include "arise/wal/plugin_abi.h"
#include "arise/backend/backend_interface.hpp"
#include "arise/backend/model_resolver.hpp"
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/input_provider_utils.hpp"
#include <span>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <iostream>
#include <cctype>
#include <fstream>
#include <unordered_map>

static ARISEPluginManifest g_manifest = {
    "NaturalLanguageProcessing Reference Plugin",
    "b891a27c-9011-4b12-c82d-11492a8719bc",
    "1.0.0",
    ARISE_PLUGIN_ABI_VERSION,
    ARISE_PLUGIN_API_VERSION,
    "NaturalLanguageProcessing",
    "ONNX",
    "Metrics,StateGraph,Backend,Calibration,WorkloadInput",
    "6.0",
    "ARISE Team"
};

struct ARISEPluginHandle {
    bool initialized = false;
    struct NLPBackend* active_backend{nullptr};
    std::string text;
};

struct NLPBackend {
    ARISEPluginHandle* owner{nullptr};
    // The backend owns every C-ABI model handle.  engine is deliberately
    // declared last, so C++ destroys it before the handles: its worker is
    // joined and request bookkeeping is released before any Ort::Session can
    // be destroyed.
    std::unordered_map<arise::backend::IModelHandle*, std::unique_ptr<arise::backend::IModelHandle>> model_handles;
    std::unordered_map<arise::backend::IModelHandle*, std::string> resolved_model_paths;
    size_t maximum_sequence_length{128};
    arise::backend::ONNXEngine engine;
};

namespace {
std::unordered_map<std::string, int64_t> load_vocabulary(const std::string& model_path) {
    const auto separator = model_path.find_last_of('/');
    const std::string vocabulary_path = (separator == std::string::npos ? "models/nlp/vocab.txt" : model_path.substr(0, separator + 1) + "vocab.txt");
    std::ifstream vocabulary(vocabulary_path);
    std::unordered_map<std::string, int64_t> ids;
    std::string token;
    for (int64_t index = 0; std::getline(vocabulary, token); ++index) ids.emplace(token, index);
    return ids;
}

std::vector<int64_t> tokenize(const std::string& text, const std::unordered_map<std::string, int64_t>& vocabulary,
                              size_t maximum_sequence_length) {
    const auto unknown = vocabulary.contains("[UNK]") ? vocabulary.at("[UNK]") : 100;
    const auto cls = vocabulary.contains("[CLS]") ? vocabulary.at("[CLS]") : 101;
    const auto sep = vocabulary.contains("[SEP]") ? vocabulary.at("[SEP]") : 102;
    std::vector<int64_t> ids{cls};
    std::string word;
    auto emit = [&] {
        if (word.empty()) return;
        const auto found = vocabulary.find(word);
        ids.push_back(found == vocabulary.end() ? unknown : found->second);
        word.clear();
    };
    for (const unsigned char character : text) {
        if (std::isalnum(character)) word.push_back(static_cast<char>(std::tolower(character)));
        else {
            emit();
            if (std::ispunct(character)) {
                const std::string punctuation(1, static_cast<char>(character));
                const auto found = vocabulary.find(punctuation);
                ids.push_back(found == vocabulary.end() ? unknown : found->second);
            }
        }
    }
    emit();
    ids.push_back(sep);
    if (ids.size() > maximum_sequence_length) {
        ids.resize(maximum_sequence_length);
        ids.back() = sep;
    }
    return ids;
}
} // namespace

#ifdef __cplusplus
extern "C" {
#endif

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
    const char* environment = std::getenv("ARISE_NLP_TEXT");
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
    *out_metrics = new CMetricDef[2];
    (*out_metrics)[0] = {"f1_score", 1, "score"};
    (*out_metrics)[1] = {"inferences_per_sec", 0, "inf/sec"};
    return 2;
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
    graph->nodes[0].escalations[2] = {"TRUNCATE_MAX_SEQ_LEN", 0};

    make_node(graph->nodes[1], "TRUNCATE_MAX_SEQ_LEN", 2, 1);
    graph->nodes[1].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[1].escalations[1] = {"EMERGENCY", 0};
    graph->nodes[1].recoveries[0] = {"NOMINAL", 10};

    make_node(graph->nodes[2], "EMERGENCY", 1, 1);
    graph->nodes[2].escalations[0] = {"SHUTDOWN", 0};
    graph->nodes[2].recoveries[0] = {"TRUNCATE_MAX_SEQ_LEN", 45};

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
    if (target == "TRUNCATE_MAX_SEQ_LEN") return t >= 74.0;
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

    if (state == "EMERGENCY" && target == "TRUNCATE_MAX_SEQ_LEN") return t < 78.0;
    if (state == "TRUNCATE_MAX_SEQ_LEN" && target == "NOMINAL") return t < 68.0;
    return false;
}

void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action_name, const CActionPayload*) {
    if (plugin == nullptr || plugin->active_backend == nullptr || action_name == nullptr) return;
    const std::string action(action_name);
    if (action == "TRUNCATE_MAX_SEQ_LEN") {
        plugin->active_backend->maximum_sequence_length = 32;
    } else if (action == "RESTORE_NOMINAL" || action == "NOMINAL") {
        plugin->active_backend->maximum_sequence_length = 128;
    }
}

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* backend_name) {
    if (backend_name == nullptr || (std::strcmp(backend_name, "ONNX") != 0 && std::strcmp(backend_name, "onnx") != 0)) return nullptr;
    auto* backend = new NLPBackend();
    backend->owner = plugin;
    if (plugin != nullptr) plugin->active_backend = backend;
    return reinterpret_cast<ARISEBackendHandle*>(backend);
}

void arise_plugin_destroy_backend(ARISEBackendHandle* backend) {
    auto* nlp_backend = reinterpret_cast<NLPBackend*>(backend);
    if (nlp_backend != nullptr && nlp_backend->owner != nullptr && nlp_backend->owner->active_backend == nlp_backend) {
        nlp_backend->owner->active_backend = nullptr;
    }
    delete nlp_backend;
}

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char* model_id, const char* model_path) {
    if (backend == nullptr || model_id == nullptr || model_path == nullptr) return nullptr;
    const auto resolved = arise::backend::resolve_model_file(model_id, model_path);
    if (!resolved) return nullptr;
    auto* nlp_backend = reinterpret_cast<NLPBackend*>(backend);
    auto loaded = nlp_backend->engine.load_model(model_id, resolved.value());
    if (!loaded) return nullptr;
    auto handle = std::move(loaded.value());
    auto* raw_handle = handle.get();
    nlp_backend->model_handles.emplace(raw_handle, std::move(handle));
    nlp_backend->resolved_model_paths.emplace(raw_handle, resolved.value());
    return reinterpret_cast<ARISEModelHandle*>(raw_handle);
}

void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (model == nullptr) return;
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    if (backend == nullptr) return;
    auto* nlp_backend = reinterpret_cast<NLPBackend*>(backend);
    nlp_backend->resolved_model_paths.erase(handle);
    nlp_backend->model_handles.erase(handle);
}

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model,
                               const CTensor* inputs, size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (backend == nullptr || model == nullptr || inputs == nullptr || num_inputs != 1 || outputs == nullptr || num_outputs == 0 ||
        inputs[0].data == nullptr || inputs[0].data_size == 0 || inputs[0].data_type != 5) return -1;
    auto* nlp_backend = reinterpret_cast<NLPBackend*>(backend);
    auto* engine = &nlp_backend->engine;
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    const std::string text(static_cast<const char*>(inputs[0].data), inputs[0].data_size);
    const auto path = nlp_backend->resolved_model_paths.find(handle);
    if (path == nlp_backend->resolved_model_paths.end()) return -1;
    const auto vocabulary = load_vocabulary(path->second);
    if (vocabulary.empty()) return -1;
    auto ids = tokenize(text, vocabulary, nlp_backend->maximum_sequence_length);
    std::vector<int64_t> mask(ids.size(), 1);
    arise::backend::Tensor input_ids{"input_ids", {1, static_cast<int64_t>(ids.size())}, arise::backend::DataType::Int64,
        std::span<uint8_t>(reinterpret_cast<uint8_t*>(ids.data()), ids.size() * sizeof(int64_t))};
    arise::backend::Tensor attention_mask{"attention_mask", {1, static_cast<int64_t>(mask.size())}, arise::backend::DataType::Int64,
        std::span<uint8_t>(reinterpret_cast<uint8_t*>(mask.data()), mask.size() * sizeof(int64_t))};
    arise::backend::InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {input_ids, attention_mask};
    auto submitted = engine->submit(std::move(request));
    if (!submitted) return -1;
    auto completed = engine->wait(submitted.value(), std::chrono::seconds(30));
    if (!completed || completed.value().status != arise::backend::InferenceStatus::Completed || completed.value().outputs.empty()) return -1;
    const auto& logits = completed.value().outputs.front();
    if (logits.data_type != arise::backend::DataType::Float32) return -1;
    const size_t bytes = logits.data.size_bytes();
    if (outputs[0].data != nullptr && outputs[0].data_size >= bytes) std::memcpy(outputs[0].data, logits.data.data(), bytes);
    else {
        outputs[0].data = std::malloc(bytes);
        if (outputs[0].data == nullptr) return -1;
        std::memcpy(outputs[0].data, logits.data.data(), bytes);
    }
    outputs[0].data_size = bytes;
    outputs[0].data_type = 0;
    return 0;
}

size_t arise_plugin_backend_get_output_count(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (backend == nullptr || model == nullptr) return 0U;
    auto* nlp_backend = reinterpret_cast<NLPBackend*>(backend);
    auto* handle = reinterpret_cast<arise::backend::IModelHandle*>(model);
    return nlp_backend->model_handles.contains(handle) ? 1U : 0U;
}

void arise_plugin_free_output(void* output) { std::free(output); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char* model_id,
                                        CWorkloadInputs* out_inputs) {
    (void)model_id;
    if (plugin == nullptr || plugin->text.empty()) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out_inputs, "text_utf8", 5, {1, static_cast<int64_t>(plugin->text.size())},
        plugin->text.data(), plugin->text.size());
}

void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}

#ifdef __cplusplus
}
#endif
