// Language-model workload on llama.cpp, CPU only, behind the ARISE plugin ABI.
// One inference is one greedy completion of a fixed prompt.
//
// Environment: ARISE_LLM_MAX_TOKENS (16), ARISE_LLM_THREADS (4). The prompt is
// ARISE_WORKLOAD_INPUT_CONFIG when set.
#include "arise/wal/input_provider_utils.hpp"
#include "arise/wal/plugin_abi.h"
#include "llama.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {
constexpr int kContext = 512;

int setting(const char* name, const int fallback, const int low, const int high) {
    const char* text = std::getenv(name);
    return text ? std::clamp(std::atoi(text), low, high) : fallback;
}

const ARISEPluginManifest manifest{
    "llama.cpp Language Model Plugin", "3f0b6a52-7c1e-4d0e-9a43-6c1a2f9d5b11", "1.0.0",
    ARISE_PLUGIN_ABI_VERSION, ARISE_PLUGIN_API_VERSION, "LanguageModel", "LlamaCpp",
    "StateGraph,Backend,WorkloadInput,HealthCheck", "6.0", "ARISE Team"};
}  // namespace

struct ARISEPluginHandle {
    std::string prompt{"Explain in one sentence what an edge computer is."};
    int token_limit{16};
    bool reduced{false};
    int models_loaded{0};
    bool last_inference_ok{true};
};
struct ARISEBackendHandle { ARISEPluginHandle* owner; };
struct ARISEModelHandle {
    llama_model* model{nullptr};
    llama_context* context{nullptr};
    llama_sampler* sampler{nullptr};
    std::string output;
    int64_t output_shape[2]{1, 0};
    ~ARISEModelHandle() {
        if (sampler) llama_sampler_free(sampler);
        if (context) llama_free(context);
        if (model) llama_model_free(model);
    }
};

namespace {
// Returns false on any llama.cpp failure.
bool complete(ARISEModelHandle& m, const std::string& user_text, const int limit) {
    const std::string prompt = "<|system|>\nYou are a concise assistant.</s>\n<|user|>\n" + user_text +
                               "</s>\n<|assistant|>\n";
    const llama_vocab* vocab = llama_model_get_vocab(m.model);
    std::vector<llama_token> tokens(kContext);
    const int count = llama_tokenize(vocab, prompt.c_str(), static_cast<int>(prompt.size()), tokens.data(),
                                     static_cast<int>(tokens.size()), true, true);
    if (count <= 0 || count + limit >= kContext) return false;
    tokens.resize(static_cast<std::size_t>(count));

    llama_memory_clear(llama_get_memory(m.context), true);
    llama_sampler_reset(m.sampler);
    m.output.clear();
    llama_token next = 0;
    llama_batch batch = llama_batch_get_one(tokens.data(), count);
    for (int produced = 0; produced < limit; ++produced) {
        if (llama_decode(m.context, batch) != 0) return false;
        next = llama_sampler_sample(m.sampler, m.context, -1);
        if (llama_vocab_is_eog(vocab, next)) break;
        char piece[256];
        const int length = llama_token_to_piece(vocab, next, piece, sizeof(piece), 0, false);
        if (length < 0) return false;
        m.output.append(piece, static_cast<std::size_t>(length));
        batch = llama_batch_get_one(&next, 1);
    }
    return true;
}
}  // namespace

extern "C" {
const ARISEPluginManifest* arise_plugin_manifest(void) { return &manifest; }

ARISEPluginHandle* arise_plugin_create(void) {
    try {
        llama_backend_init();
        return new ARISEPluginHandle{};
    } catch (...) {
        return nullptr;
    }
}
void arise_plugin_destroy(ARISEPluginHandle* plugin) { delete plugin; }
int arise_plugin_initialize(ARISEPluginHandle* plugin) { return plugin ? 0 : -1; }

int arise_plugin_configure(ARISEPluginHandle* plugin, const char* config) {
    if (!plugin) return -1;
    try {
        if (config && *config) plugin->prompt = config;
        plugin->token_limit = setting("ARISE_LLM_MAX_TOKENS", 16, 1, 256);
        return 0;
    } catch (...) {
        return -1;
    }
}
int arise_plugin_start(ARISEPluginHandle* plugin) { return plugin ? 0 : -1; }
int arise_plugin_stop(ARISEPluginHandle* plugin) { return plugin ? 0 : -1; }
int arise_plugin_shutdown(ARISEPluginHandle*) { return 0; }

int arise_plugin_health_check(ARISEPluginHandle* plugin) {
    if (!plugin || plugin->models_loaded == 0) return -1;  // nothing to judge yet
    return plugin->last_inference_ok ? 1 : 0;
}

CStateGraph* arise_plugin_get_graph(ARISEPluginHandle*) {
    static CStateTransition hot[]{{"REDUCE_TOKENS", 0}};
    static CStateTransition cool[]{{"NOMINAL", 30}};
    static CStateNode nodes[]{{"NOMINAL", hot, 1, nullptr, 0}, {"REDUCE_TOKENS", nullptr, 0, cool, 1}};
    return new CStateGraph{"NOMINAL", nodes, 2};
}
void arise_plugin_free_graph(CStateGraph* graph) { delete graph; }

namespace {
bool temperature(const CTelemetryMetric* metrics, const size_t n, double& value) {
    for (size_t i = 0; i < n; ++i) {
        if (std::strcmp(metrics[i].key, "temp_cpu") == 0) { value = metrics[i].value; return true; }
    }
    return false;
}
}  // namespace
bool arise_plugin_eval_escalation(ARISEPluginHandle*, const char*, const char*, const CTelemetryMetric* m, size_t n) {
    double t = 0.0;
    return temperature(m, n, t) && t >= 78.0;
}
bool arise_plugin_eval_recovery(ARISEPluginHandle*, const char*, const char*, const CTelemetryMetric* m, size_t n) {
    double t = 0.0;
    return temperature(m, n, t) && t < 70.0;
}
void arise_plugin_execute_action(ARISEPluginHandle* plugin, const char* action, const CActionPayload*) {
    if (!plugin || !action) return;
    plugin->reduced = std::strcmp(action, "REDUCE_TOKENS") == 0;
}

ARISEBackendHandle* arise_plugin_create_backend(ARISEPluginHandle* plugin, const char* name) {
    if (!plugin || !name || std::strcmp(name, "LlamaCpp") != 0) return nullptr;
    plugin->last_inference_ok = true;
    return new (std::nothrow) ARISEBackendHandle{plugin};
}
void arise_plugin_destroy_backend(ARISEBackendHandle* backend) { delete backend; }

ARISEModelHandle* arise_plugin_backend_load_model(ARISEBackendHandle* backend, const char*, const char* path) {
    if (!backend || !path) return nullptr;
    try {
        auto handle = std::make_unique<ARISEModelHandle>();
        auto model_params = llama_model_default_params();
        model_params.n_gpu_layers = 0;
        handle->model = llama_model_load_from_file(path, model_params);
        if (!handle->model) return nullptr;
        auto context_params = llama_context_default_params();
        context_params.n_ctx = kContext;
        context_params.n_batch = kContext;
        context_params.n_threads = context_params.n_threads_batch = setting("ARISE_LLM_THREADS", 4, 1, 64);
        handle->context = llama_init_from_model(handle->model, context_params);
        if (!handle->context) return nullptr;
        handle->sampler = llama_sampler_chain_init(llama_sampler_chain_default_params());
        llama_sampler_chain_add(handle->sampler, llama_sampler_init_greedy());
        ++backend->owner->models_loaded;
        return handle.release();
    } catch (...) {
        return nullptr;
    }
}
void arise_plugin_backend_unload_model(ARISEBackendHandle* backend, ARISEModelHandle* model) {
    if (model && backend) --backend->owner->models_loaded;
    delete model;
}
size_t arise_plugin_backend_get_output_count(ARISEBackendHandle*, ARISEModelHandle* model) { return model ? 1 : 0; }

int arise_plugin_backend_infer(ARISEBackendHandle* backend, ARISEModelHandle* model, const CTensor* inputs,
                               size_t num_inputs, CTensor* outputs, size_t num_outputs) {
    if (!backend || !model || !inputs || num_inputs != 1 || !outputs || num_outputs != 1 ||
        !inputs[0].data || inputs[0].data_type != 5) return -1;
    auto& owner = *backend->owner;
    owner.last_inference_ok = false;
    try {
        const std::string text(static_cast<const char*>(inputs[0].data), inputs[0].data_size);
        const int limit = owner.reduced ? std::max(1, owner.token_limit / 2) : owner.token_limit;
        if (!complete(*model, text, limit)) return -1;
        const std::size_t bytes = model->output.size();
        outputs[0].data = std::malloc(std::max<std::size_t>(bytes, 1));
        if (!outputs[0].data) return -1;
        std::memcpy(outputs[0].data, model->output.data(), bytes);
        outputs[0].data_size = bytes;
        outputs[0].data_type = 5;
        model->output_shape[1] = static_cast<int64_t>(bytes);
        outputs[0].shape = model->output_shape;
        outputs[0].num_dims = 2;
        outputs[0].name = "completion";
        owner.last_inference_ok = true;
        return 0;
    } catch (...) {
        return -1;
    }
}
void arise_plugin_free_output(void* data) { std::free(data); }

int arise_plugin_create_workload_inputs(ARISEPluginHandle* plugin, const char*, CWorkloadInputs* out) {
    if (!plugin || plugin->prompt.empty()) return -1;
    return arise::wal::input_detail::allocate_single_tensor(
        out, "prompt_utf8", 5, {1, static_cast<int64_t>(plugin->prompt.size())}, plugin->prompt.data(),
        plugin->prompt.size());
}
void arise_plugin_free_workload_inputs(CWorkloadInputs* inputs) {
    arise::wal::input_detail::free_workload_inputs(inputs);
}
}  // extern "C"
