#include "arise/wal/plugin_manager.hpp"
#include "arise/wal/sha256.hpp"
#include <atomic>
#include <deque>
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <cstring>

namespace fs = std::filesystem;

namespace arise {
namespace wal {

#define BIND_SYM(resolve, name) \
    reinterpret_cast<decltype(fn_##name)>(resolve("arise_plugin_" #name))

// Wrapper for the Backend C API to C++ IBackendEngine
class PluginBackendWrapper : public arise::backend::IBackendEngine {
public:
    PluginBackendWrapper(std::shared_ptr<PluginWrapper> plugin, ARISEBackendHandle* backend_handle)
        : plugin_(std::move(plugin)), backend_handle_(backend_handle) {}

    ~PluginBackendWrapper() override {
        if (backend_handle_ && plugin_->fn_destroy_backend) {
            plugin_->fn_destroy_backend(backend_handle_);
        }
    }

    class ModelHandle : public arise::backend::IModelHandle {
    public:
        ModelHandle(std::shared_ptr<PluginWrapper> plugin, ARISEBackendHandle* backend, ARISEModelHandle* handle, std::string id)
            : plugin_(std::move(plugin)), backend_(backend), handle_(handle), id_(std::move(id)) {}
        
        ~ModelHandle() override {
            if (handle_ && plugin_->fn_backend_unload) {
                plugin_->fn_backend_unload(backend_, handle_);
            }
        }
        
        const std::string& get_id() const override { return id_; }
        
        ARISEModelHandle* handle() const { return handle_; }
    private:
        std::shared_ptr<PluginWrapper> plugin_;
        ARISEBackendHandle* backend_;
        ARISEModelHandle* handle_;
        std::string id_;
    };

    Result<std::unique_ptr<arise::backend::IModelHandle>> load_model(const std::string& model_id, const std::string& model_path) override {
        if (!plugin_->fn_backend_load) return Error(ErrorCode::invalid_argument, "Plugin missing backend load function");
        ARISEModelHandle* m_handle = plugin_->fn_backend_load(backend_handle_, model_id.c_str(), model_path.c_str());
        if (!m_handle) return Error(ErrorCode::io_failure, "Plugin failed to load model");
        
        std::unique_ptr<arise::backend::IModelHandle> ptr = std::make_unique<ModelHandle>(plugin_, backend_handle_, m_handle, model_id);
        return ptr;
    }

    Result<void> infer(arise::backend::IModelHandle* active_handle, 
                       std::span<const arise::backend::Tensor> inputs, 
                       std::span<arise::backend::Tensor> outputs) override {
        if (!plugin_->fn_backend_infer) return Error(ErrorCode::not_found, "Plugin missing backend infer function");
        
        auto* mh = dynamic_cast<ModelHandle*>(active_handle);
        if (!mh) return Error(ErrorCode::invalid_argument, "Invalid model handle passed to PluginBackendWrapper");

        std::vector<CTensor> c_inputs;
        for (const auto& t : inputs) {
            c_inputs.push_back({t.name.c_str(), t.shape.data(), t.shape.size(), 
                                static_cast<int>(t.data_type), 
                                reinterpret_cast<void*>(t.data.data()), t.data.size_bytes()});
        }
        
        std::vector<CTensor> c_outputs;
        for (auto& t : outputs) {
            c_outputs.push_back({t.name.c_str(), t.shape.data(), t.shape.size(), 
                                 static_cast<int>(t.data_type), 
                                 reinterpret_cast<void*>(t.data.data()), t.data.size_bytes()});
        }

        int res = plugin_->fn_backend_infer(backend_handle_, mh->handle(), 
                                            c_inputs.data(), c_inputs.size(),
                                            c_outputs.data(), c_outputs.size());
        
        if (res != 0 && plugin_->isolated()) {
            if (res == kWorkerCrashed) return Error(ErrorCode::io_failure, "plugin worker crashed during inference");
            if (res == kWorkerTimeout) return Error(ErrorCode::io_failure, "plugin worker timed out and was killed");
            if (res == kWorkerRestarted) return Error(ErrorCode::io_failure, "plugin worker was restarted; the model must be reloaded");
        }
        if (res != 0) return Error(ErrorCode::io_failure, "Plugin inference failed with code " + std::to_string(res));

        for (size_t i = 0; i < outputs.size(); ++i) {
            if (c_outputs[i].name != nullptr) {
                outputs[i].name = c_outputs[i].name;
            }
            if (c_outputs[i].shape != nullptr && c_outputs[i].num_dims > 0) {
                outputs[i].shape.assign(c_outputs[i].shape,
                                        c_outputs[i].shape + c_outputs[i].num_dims);
            }
            if (c_outputs[i].data_type >= static_cast<int>(arise::backend::DataType::Float32) &&
                c_outputs[i].data_type <= static_cast<int>(arise::backend::DataType::UTF8)) {
                outputs[i].data_type = static_cast<arise::backend::DataType>(c_outputs[i].data_type);
            }
            if (c_outputs[i].data && c_outputs[i].data != outputs[i].data.data()) {
                // Plugin allocated output buffer (fallback path when input outputs[i].data == nullptr)
                auto buf = std::make_shared<std::vector<uint8_t>>(
                    reinterpret_cast<const uint8_t*>(c_outputs[i].data),
                    reinterpret_cast<const uint8_t*>(c_outputs[i].data) + c_outputs[i].data_size
                );
                outputs[i].owning_buffer = buf;
                outputs[i].data = std::span<uint8_t>(buf->data(), buf->size());
                if (plugin_->fn_free_output) {
                    plugin_->fn_free_output(c_outputs[i].data);
                } else {
                    std::free(c_outputs[i].data);
                }
            } else if (c_outputs[i].data) {
                outputs[i].data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(c_outputs[i].data), c_outputs[i].data_size);
            }
        }
        return {};
    }

    arise::backend::BackendCapabilities get_capabilities() const override {
        arise::backend::BackendCapabilities caps;
        caps.supports_async = true;
        caps.supports_streaming = false;
        caps.supports_batching = false;
        caps.supports_quantization = false;
        caps.supported_tensor_formats = {"1D", "2D", "3D", "4D"};
        caps.supported_precisions = {arise::backend::DataType::Float32, arise::backend::DataType::Int8, arise::backend::DataType::UInt8, arise::backend::DataType::Int32};
        caps.supported_devices = {"CPU"};
        return caps;
    }

    Result<uint64_t> submit(arise::backend::InferenceRequest request) override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (request.request_id == 0) {
            request.request_id = next_request_id_++;
        }
        uint64_t id = request.request_id;
        auto item = std::make_shared<RequestItem>();
        item->request = std::move(request);
        item->status = arise::backend::InferenceStatus::Pending;
        item->result.request_id = id;
        item->result.status = arise::backend::InferenceStatus::Pending;

        all_requests_[id] = item;
        request_history_.push_back(id);
        while (request_history_.size() > kRetainedRequests) {
            all_requests_.erase(request_history_.front());
            request_history_.pop_front();
        }

        if (!item->request.model_handle) {
            item->status = arise::backend::InferenceStatus::Failed;
            item->result.status = arise::backend::InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::invalid_argument, "Null model handle");
            return id;
        }

        if (plugin_->fn_backend_get_output_count == nullptr) {
            item->status = arise::backend::InferenceStatus::Failed;
            item->result.status = arise::backend::InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::not_found,
                "Plugin backend does not declare its output descriptor count");
            return id;
        }

        auto* model_handle = dynamic_cast<ModelHandle*>(item->request.model_handle);
        if (model_handle == nullptr) {
            item->status = arise::backend::InferenceStatus::Failed;
            item->result.status = arise::backend::InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::invalid_argument,
                "Invalid model handle passed to PluginBackendWrapper");
            return id;
        }
        const size_t output_count = plugin_->fn_backend_get_output_count(backend_handle_,
                                                                           model_handle->handle());
        if (output_count == 0 || output_count > 32) {
            item->status = arise::backend::InferenceStatus::Failed;
            item->result.status = arise::backend::InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::invalid_input,
                "Plugin backend declared an invalid output descriptor count");
            return id;
        }

        // The C ABI permits plugins to allocate each output when supplied an
        // empty descriptor. Allocate exactly the model-declared descriptor
        // count, then copy every plugin-owned buffer into RAII Tensor storage.
        std::vector<arise::backend::Tensor> outputs(output_count);
        auto infer_res = infer(item->request.model_handle, item->request.inputs, outputs);
        item->request.inputs.clear();
        if (!infer_res) {
            item->status = arise::backend::InferenceStatus::Failed;
            item->result.status = arise::backend::InferenceStatus::Failed;
            item->result.error = infer_res.error();
        } else {
            item->status = arise::backend::InferenceStatus::Completed;
            item->result.status = arise::backend::InferenceStatus::Completed;
            item->result.outputs = std::move(outputs);
        }
        return id;
    }

    Result<arise::backend::InferenceStatus> poll(uint64_t request_id) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = all_requests_.find(request_id);
        if (it == all_requests_.end()) return Error(ErrorCode::not_found, "Request not found");
        return it->second->status;
    }

    Result<arise::backend::InferenceResult> wait(uint64_t request_id, std::chrono::milliseconds /*timeout*/) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = all_requests_.find(request_id);
        if (it == all_requests_.end()) return Error(ErrorCode::not_found, "Request not found");
        return it->second->result;
    }

    Result<void> cancel(uint64_t request_id) override {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = all_requests_.find(request_id);
        if (it == all_requests_.end()) return Error(ErrorCode::not_found, "Request not found");
        it->second->status = arise::backend::InferenceStatus::Cancelled;
        it->second->result.status = arise::backend::InferenceStatus::Cancelled;
        it->second->result.error = Error(ErrorCode::cancelled, "Cancelled");
        return {};
    }

    Result<arise::backend::InferenceResult> get_result(uint64_t request_id) override {
        return wait(request_id, std::chrono::milliseconds(0));
    }

private:
    struct RequestItem {
        arise::backend::InferenceRequest request;
        arise::backend::InferenceStatus status{arise::backend::InferenceStatus::Pending};
        arise::backend::InferenceResult result;
    };

    std::shared_ptr<PluginWrapper> plugin_;
    ARISEBackendHandle* backend_handle_;
    std::atomic<uint64_t> next_request_id_{1};
    mutable std::mutex mutex_;
    std::unordered_map<uint64_t, std::shared_ptr<RequestItem>> all_requests_;
    // submit() is synchronous, so every older entry is already finished.
    static constexpr std::size_t kRetainedRequests = 16;
    std::deque<uint64_t> request_history_;
};

// PluginWrapper Implementation

PluginWrapper::PluginWrapper(std::shared_ptr<void> dl_handle, const ARISEPluginManifest* manifest, std::shared_ptr<Logger> logger)
    : PluginWrapper(dl_handle, manifest, std::move(logger),
                    [raw = dl_handle.get()](const char* symbol) { return dlsym(raw, symbol); }) {}

PluginWrapper::PluginWrapper(std::shared_ptr<void> context, const ARISEPluginManifest* manifest,
                             std::shared_ptr<Logger> logger, const SymbolResolver& resolve)
    : dl_handle_(std::move(context)), manifest_(manifest), logger_(std::move(logger)) {
    fn_create = BIND_SYM(resolve, create);
    fn_destroy = BIND_SYM(resolve, destroy);
    fn_initialize = BIND_SYM(resolve, initialize);
    fn_configure = BIND_SYM(resolve, configure);
    fn_start = BIND_SYM(resolve, start);
    fn_pause = BIND_SYM(resolve, pause);
    fn_resume = BIND_SYM(resolve, resume);
    fn_stop = BIND_SYM(resolve, stop);
    fn_shutdown = BIND_SYM(resolve, shutdown);
    fn_acquire = reinterpret_cast<decltype(fn_acquire)>(resolve("arise_plugin_acquire"));
    fn_release = reinterpret_cast<decltype(fn_release)>(resolve("arise_plugin_release"));
    fn_health_check = reinterpret_cast<decltype(fn_health_check)>(resolve("arise_plugin_health_check"));
    fn_get_metrics = BIND_SYM(resolve, get_metrics);
    fn_free_metrics = BIND_SYM(resolve, free_metrics);
    fn_get_graph = BIND_SYM(resolve, get_graph);
    fn_free_graph = BIND_SYM(resolve, free_graph);
    fn_eval_esc = reinterpret_cast<decltype(fn_eval_esc)>(resolve("arise_plugin_eval_escalation"));
    fn_eval_rec = reinterpret_cast<decltype(fn_eval_rec)>(resolve("arise_plugin_eval_recovery"));
    fn_get_resources = BIND_SYM(resolve, get_resources);
    fn_free_resources = BIND_SYM(resolve, free_resources);

    fn_run_calibration_harness = BIND_SYM(resolve, run_calibration_harness);
    fn_execute_action = BIND_SYM(resolve, execute_action);
    fn_get_telemetry_keys = BIND_SYM(resolve, get_telemetry_keys);
    fn_free_telemetry_keys = BIND_SYM(resolve, free_telemetry_keys);
    fn_get_qos_hints = reinterpret_cast<decltype(fn_get_qos_hints)>(resolve("arise_plugin_get_default_qos_hints"));
    fn_free_qos_hints = BIND_SYM(resolve, free_qos_hints);
    fn_create_backend = BIND_SYM(resolve, create_backend);
    fn_destroy_backend = BIND_SYM(resolve, destroy_backend);
    fn_backend_load = reinterpret_cast<decltype(fn_backend_load)>(resolve("arise_plugin_backend_load_model"));
    fn_backend_unload = reinterpret_cast<decltype(fn_backend_unload)>(resolve("arise_plugin_backend_unload_model"));
    fn_backend_infer = BIND_SYM(resolve, backend_infer);
    fn_backend_get_output_count = reinterpret_cast<decltype(fn_backend_get_output_count)>(
        resolve("arise_plugin_backend_get_output_count"));
    fn_free_output = reinterpret_cast<decltype(fn_free_output)>(resolve("arise_plugin_free_output"));
    fn_create_workload_inputs = BIND_SYM(resolve, create_workload_inputs);
    fn_free_workload_inputs = BIND_SYM(resolve, free_workload_inputs);

    if (!fn_create || !fn_destroy || !fn_initialize) {
        throw std::runtime_error("Plugin is missing required C ABI symbols");
    }

    try {
        instance_ = fn_create();
        if (!instance_) {
            throw std::runtime_error("Plugin failed to create instance");
        }
    } catch (...) {
        throw std::runtime_error("Plugin threw exception during create()");
    }
}

PluginWrapper::~PluginWrapper() {
    if (instance_ && fn_destroy) {
        try { fn_destroy(instance_); } catch (...) {}
    }
}

std::string PluginWrapper::plugin_name() const {
    return manifest_ ? manifest_->plugin_name : "Unknown";
}

std::optional<bool> PluginWrapper::health_check() {
    if (!fn_health_check) return std::nullopt;
    const int result = fn_health_check(instance_);
    if (result < 0) return std::nullopt;
    return result > 0;
}

bool PluginWrapper::supports_restart() const {
    return !manifest_ || !manifest_->capabilities ||
           std::string(manifest_->capabilities).find("no_auto_restart") == std::string::npos;
}

std::vector<MetricDef> PluginWrapper::declared_metrics() const {
    if (!fn_get_metrics || !fn_free_metrics) return {};
    CMetricDef* c_metrics = nullptr;
    size_t count = fn_get_metrics(instance_, &c_metrics);
    std::vector<MetricDef> result;
    for (size_t i = 0; i < count; ++i) {
        MetricType type = MetricType::Custom;
        if (c_metrics[i].type == 0) type = MetricType::Rate;
        else if (c_metrics[i].type == 1) type = MetricType::Quality;
        else if (c_metrics[i].type == 2) type = MetricType::Latency;
        result.push_back({c_metrics[i].name, type, c_metrics[i].unit});
    }
    if (c_metrics) fn_free_metrics(c_metrics);
    return result;
}

StateGraph PluginWrapper::state_graph() const {
    if (!fn_get_graph || !fn_free_graph || !fn_eval_esc || !fn_eval_rec) return {};
    
    CStateGraph* c_graph = fn_get_graph(instance_);
    if (!c_graph) return {};

    StateGraph result;
    result.initial_state = c_graph->initial_state;

    auto map_to_c = [](const TelemetrySnapshot& snap, std::vector<CTelemetryMetric>& c_metrics) {
        for (const auto& kv : snap) {
            c_metrics.push_back({kv.first.c_str(), kv.second});
        }
    };

    for (size_t i = 0; i < c_graph->num_nodes; ++i) {
        CStateNode* c_node = &c_graph->nodes[i];
        StateNode node;
        node.name = c_node->name;

        for (size_t j = 0; j < c_node->num_escalations; ++j) {
            CStateTransition* c_trans = &c_node->escalations[j];
            StateTransition trans;
            trans.target_state = c_trans->target_state;
            trans.dwell_time_s = c_trans->dwell_time_s;
            std::string state_name = node.name;
            std::string target_name = trans.target_state;
            auto instance = instance_;
            auto fn_esc = fn_eval_esc;
            
            trans.escalation_condition = [instance, fn_esc, state_name, target_name, map_to_c](const TelemetrySnapshot& snap) {
                std::vector<CTelemetryMetric> c_metrics;
                map_to_c(snap, c_metrics);
                return fn_esc(instance, state_name.c_str(), target_name.c_str(), c_metrics.data(), c_metrics.size());
            };
            node.escalations.push_back(trans);
        }

        for (size_t j = 0; j < c_node->num_recoveries; ++j) {
            CStateTransition* c_trans = &c_node->recoveries[j];
            StateTransition trans;
            trans.target_state = c_trans->target_state;
            trans.dwell_time_s = c_trans->dwell_time_s;
            std::string state_name = node.name;
            std::string target_name = trans.target_state;
            auto instance = instance_;
            auto fn_rec = fn_eval_rec;
            
            trans.recovery_condition = [instance, fn_rec, state_name, target_name, map_to_c](const TelemetrySnapshot& snap) {
                std::vector<CTelemetryMetric> c_metrics;
                map_to_c(snap, c_metrics);
                return fn_rec(instance, state_name.c_str(), target_name.c_str(), c_metrics.data(), c_metrics.size());
            };
            node.recoveries.push_back(trans);
        }

        result.nodes[node.name] = node;
    }

    fn_free_graph(c_graph);
    return result;
}

void PluginWrapper::execute_action(const std::string& name, const std::any& arg) {
        if (!fn_execute_action) return;
        CActionPayload payload;
        
        if (arg.type() == typeid(std::string)) {
            const auto& val = std::any_cast<const std::string&>(arg);
            if (val.size() > 1024) return; // Prevent oversized payload
            payload.type = ARISE_ACTION_MODEL_SWITCH;
            payload.data.model_switch.model_id = val.c_str();
            payload.data.model_switch.model_id_len = val.size();
        } else if (arg.type() == typeid(const char*)) {
            const char* val = std::any_cast<const char*>(arg);
            if (!val) return;
            size_t len = std::strlen(val);
            if (len > 1024) return; // Prevent oversized payload
            payload.type = ARISE_ACTION_MODEL_SWITCH;
            payload.data.model_switch.model_id = val;
            payload.data.model_switch.model_id_len = len;
        } else if (arg.type() == typeid(float)) {
            float val = std::any_cast<float>(arg);
            if (name == "quality_scale") {
                payload.type = ARISE_ACTION_QUALITY_SCALE;
                payload.data.quality_scale.scale = val;
            } else {
                payload.type = ARISE_ACTION_RATE_CHANGE;
                payload.data.rate_change.target_rate = val;
            }
        } else if (arg.type() == typeid(double)) {
            double val = std::any_cast<double>(arg);
            if (name == "quality_scale") {
                payload.type = ARISE_ACTION_QUALITY_SCALE;
                payload.data.quality_scale.scale = static_cast<float>(val);
            } else {
                payload.type = ARISE_ACTION_RATE_CHANGE;
                payload.data.rate_change.target_rate = static_cast<float>(val);
            }
        } else if (arg.type() == typeid(std::pair<std::string, std::string>)) {
            const auto& val = std::any_cast<const std::pair<std::string, std::string>&>(arg);
            if (val.first.size() > 1024 || val.second.size() > 1024) return; // Oversized
            payload.type = ARISE_ACTION_GENERIC_KV;
            payload.data.generic_kv.key = val.first.c_str();
            payload.data.generic_kv.key_len = val.first.size();
            payload.data.generic_kv.value = val.second.c_str();
            payload.data.generic_kv.value_len = val.second.size();
        } else {
            if (logger_) logger_->log(LogLevel::error, "PluginWrapper", "Action payload type unsupported: " + name);
            return; // Reject malformed payloads without crashing
        }
        
        try {
            fn_execute_action(instance_, name.c_str(), &payload);
        } catch (...) {
            if (logger_) logger_->log(LogLevel::error, "PluginWrapper", "Plugin crashed during execute_action: " + name);
        }
}

void PluginWrapper::register_actions(ActionRegistry& registry) {
    if (!fn_execute_action) return;
    const auto handler = [this](const std::string& name, const std::any& arg) { execute_action(name, arg); };

    registry.register_action("model_switch", [handler](const std::any& arg) { handler("model_switch", arg); });
    registry.register_action("rate_change", [handler](const std::any& arg) { handler("rate_change", arg); });
    registry.register_action("quality_scale", [handler](const std::any& arg) { handler("quality_scale", arg); });
    registry.register_action("generic_kv", [handler](const std::any& arg) { handler("generic_kv", arg); });
}

std::vector<double> PluginWrapper::run_calibration_harness(const std::string& model_id, size_t sample_count) {
    if (!fn_run_calibration_harness) return {};
    std::vector<CCalibrationSample> samples(sample_count);
    fn_run_calibration_harness(instance_, model_id.c_str(), sample_count, samples.data());
    std::vector<double> latencies;
    latencies.reserve(sample_count);
    for (size_t i = 0; i < sample_count; ++i) {
        latencies.push_back(samples[i].latency_ms);
    }
    return latencies;
}



ResourceProfile PluginWrapper::resource_profile() const {
    if (!fn_get_resources || !fn_free_resources) return {0, 0, {}};
    CResourceProfile* c_prof = fn_get_resources(instance_);
    if (!c_prof) return {0, 0, {}};
    ResourceProfile result;
    result.expected_memory_bytes = c_prof->expected_memory_bytes;
    result.expected_storage_bytes = c_prof->expected_storage_bytes;
    for (size_t i = 0; i < c_prof->num_compute_units; ++i) {
        result.compute_units.push_back(c_prof->compute_units[i]);
    }
    fn_free_resources(c_prof);
    return result;
}

bool PluginWrapper::configure(const std::string& config_json) {
    if (!fn_configure) return true; // Optional
    try { return fn_configure(instance_, config_json.c_str()) == 0; } catch (...) { return false; }
}

std::vector<std::string> PluginWrapper::supported_telemetry_keys() const {
    if (!fn_get_telemetry_keys || !fn_free_telemetry_keys) return {};
    const char** keys = nullptr;
    size_t count = fn_get_telemetry_keys(instance_, &keys);
    std::vector<std::string> result;
    for (size_t i = 0; i < count; ++i) result.push_back(keys[i]);
    if (keys) fn_free_telemetry_keys(keys);
    return result;
}

std::map<std::string, std::string> PluginWrapper::default_qos_hints() const {
    if (!fn_get_qos_hints || !fn_free_qos_hints) return {};
    CQoSHint* hints = nullptr;
    size_t count = fn_get_qos_hints(instance_, &hints);
    std::map<std::string, std::string> result;
    for (size_t i = 0; i < count; ++i) result[hints[i].key] = hints[i].value;
    if (hints) fn_free_qos_hints(hints);
    return result;
}

std::shared_ptr<arise::backend::IBackendEngine> PluginWrapper::create_backend(const std::string& backend_name) {
    if (!fn_create_backend) return nullptr;
    ARISEBackendHandle* bh = fn_create_backend(instance_, backend_name.c_str());
    if (!bh) return nullptr;
    
    // We cannot use shared_from_this() cleanly without inheriting std::enable_shared_from_this, 
    // but the caller (PluginManager) manages our lifetime, and the backend is tied to us.
    // We will just pass a copy of the shared_ptr to the backend wrapper. Wait, we don't have it here.
    // Hack for now: we are inside PluginWrapper, but we don't have our own shared_ptr. 
    // Actually, we can just return a bare PluginBackendWrapper and let it keep a raw pointer or similar?
    // It's safer to pass a dummy shared_ptr or require enable_shared_from_this. Let's just use raw pointers for now 
    // and assume Plugin outlives Backend (it always does in ARISE).
    // Or just store the backend handles internally and destroy them on plugin destroy.
    return std::make_shared<PluginBackendWrapper>(std::shared_ptr<PluginWrapper>(this, [](PluginWrapper*){}), bh);
}

std::optional<arise::backend::WorkloadInputProvider> PluginWrapper::workload_input_provider() {
    if (fn_create_workload_inputs == nullptr || fn_free_workload_inputs == nullptr) return std::nullopt;
    return arise::backend::WorkloadInputProvider{
        [this](const ModelSpec& model) -> Result<std::vector<arise::backend::Tensor>> {
            CWorkloadInputs c_inputs{};
            const int status = fn_create_workload_inputs(instance_, model.id.c_str(), &c_inputs);
            struct Release final {
                decltype(fn_free_workload_inputs) free_inputs;
                CWorkloadInputs* inputs;
                ~Release() { if (free_inputs != nullptr) free_inputs(inputs); }
            } release{fn_free_workload_inputs, &c_inputs};
            if (status != 0) {
                return Error(ErrorCode::runtime_execution_failure,
                             "plugin did not produce workload inputs for model '" + model.id + "'");
            }
            if (c_inputs.num_tensors == 0 || c_inputs.tensors == nullptr || c_inputs.num_tensors > 32) {
                return Error(ErrorCode::invalid_input, "plugin returned an invalid workload-input tensor list");
            }

            std::vector<arise::backend::Tensor> inputs;
            inputs.reserve(c_inputs.num_tensors);
            for (size_t index = 0; index < c_inputs.num_tensors; ++index) {
                const CTensor& source = c_inputs.tensors[index];
                if (source.name == nullptr || source.name[0] == '\0' || source.shape == nullptr ||
                    source.num_dims == 0 || source.num_dims > 8 || source.data == nullptr || source.data_size == 0 ||
                    source.data_type < static_cast<int>(arise::backend::DataType::Float32) ||
                    source.data_type > static_cast<int>(arise::backend::DataType::UTF8)) {
                    return Error(ErrorCode::invalid_input, "plugin returned an invalid workload-input tensor");
                }
                auto buffer = std::make_shared<std::vector<uint8_t>>(source.data_size);
                std::memcpy(buffer->data(), source.data, source.data_size);
                arise::backend::Tensor tensor;
                tensor.name = source.name;
                tensor.shape.assign(source.shape, source.shape + source.num_dims);
                tensor.data_type = static_cast<arise::backend::DataType>(source.data_type);
                tensor.data = std::span<uint8_t>(buffer->data(), buffer->size());
                tensor.owning_buffer = std::move(buffer);
                inputs.push_back(std::move(tensor));
            }
            return inputs;
        }};
}

bool PluginWrapper::initialize() {
    if (!fn_initialize) return false;
    try { return fn_initialize(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::acquire() {
    if (!fn_acquire) return true;
    try { return fn_acquire(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::start() {
    if (!fn_start) return false;
    try { return fn_start(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::pause() {
    if (!fn_pause) return false;
    try { return fn_pause(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::resume() {
    if (!fn_resume) return false;
    try { return fn_resume(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::stop() {
    if (!fn_stop) return false;
    try { return fn_stop(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::release() {
    if (!fn_release) return true;
    try { return fn_release(instance_) == 0; } catch (...) { return false; }
}

bool PluginWrapper::shutdown() {
    if (!fn_shutdown) return false;
    try { return fn_shutdown(instance_) == 0; } catch (...) { return false; }
}

// ----------------------------------------------------------------------------
// PluginManager
// ----------------------------------------------------------------------------

PluginManager::PluginManager(std::shared_ptr<Logger> logger)
    : logger_(std::move(logger)) {}

PluginManager::~PluginManager() {
    registry_.clear();
    registry_by_uuid_.clear();
}

bool PluginManager::verify_plugin_integrity(const std::filesystem::path& plugin_path) {
    if (!trust_required_) return true;
    const auto listed = trusted_.find(plugin_path.filename().string());
    if (listed == trusted_.end()) return false;
    const auto actual = sha256_file(plugin_path);
    return actual && *actual == listed->second;
}

#ifndef ARISE_DEFAULT_PLUGIN_DIR
#define ARISE_DEFAULT_PLUGIN_DIR "/usr/lib/arise/plugins"
#endif

void PluginManager::discover_plugins(const std::string& directory_path) {
    fs::path target_dir;
    std::string searched_paths;

    if (!directory_path.empty()) {
        std::error_code ec;
        if (fs::is_directory(directory_path, ec) && !ec) {
            target_dir = directory_path;
        } else {
            searched_paths = directory_path;
        }
    } else {
        std::vector<fs::path> candidates;
        const char* env_dir = std::getenv("ARISE_PLUGIN_DIR");
        if (env_dir != nullptr && *env_dir != '\0') {
            candidates.push_back(env_dir);
        }
        candidates.push_back(ARISE_DEFAULT_PLUGIN_DIR);
        candidates.push_back("./build");
        candidates.push_back(".");

        for (const auto& candidate : candidates) {
            std::error_code ec;
            if (fs::is_directory(candidate, ec) && !ec) {
                target_dir = candidate;
                break;
            }
            if (!searched_paths.empty()) searched_paths += ", ";
            searched_paths += candidate.string();
        }
    }

    if (target_dir.empty()) {
        logger_->log(LogLevel::warning, "PluginManager", "No valid plugin directory found. Searched candidates: [" + searched_paths + "]");
        return;
    }

    logger_->log(LogLevel::info, "PluginManager", "Discovering plugins in directory: " + target_dir.string());

    fs::path trust = trust_file_;
    if (const char* env = std::getenv("ARISE_PLUGIN_TRUST_FILE"); trust.empty() && env != nullptr && *env != '\0') trust = env;
    std::error_code exists_error;
    if (trust.empty() && fs::exists(target_dir / "trusted.sha256", exists_error)) trust = target_dir / "trusted.sha256";
    trust_required_ = !trust.empty();
    trusted_.clear();
    if (trust_required_) {
        // A named list that cannot be read trusts nothing.
        if (auto list = read_sha256_list(trust)) trusted_ = std::move(*list);
        else logger_->log(LogLevel::error, "PluginManager", "Cannot read plugin trust list " + trust.string());
    } else {
        logger_->log(LogLevel::warning, "PluginManager", "No plugin trust list: plugin files are not verified");
    }

    for (const auto& entry : fs::directory_iterator(target_dir)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".so") continue;
        if (!verify_plugin_integrity(entry.path())) {
            logger_->log(LogLevel::error, "PluginManager", "Integrity check failed, not loading: " + entry.path().string());
            continue;
        }

        if (isolation_) {
            // Nothing from the file is mapped into this process.
            if (auto wrapper = make_isolated_plugin(entry.path(), *isolation_, logger_)) {
                register_plugin(std::move(wrapper), entry.path());
            }
            continue;
        }

        void* raw_handle = dlopen(entry.path().c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!raw_handle) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Failed to load ") + entry.path().c_str() + ": " + dlerror());
            continue;
        }
        std::shared_ptr<void> handle(raw_handle, [](void* h) { dlclose(h); });

        auto fn_manifest = reinterpret_cast<const ARISEPluginManifest* (*)()>(dlsym(handle.get(), "arise_plugin_manifest"));
        if (!fn_manifest) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Plugin missing arise_plugin_manifest: ") + entry.path().c_str());
            continue;
        }

        const ARISEPluginManifest* manifest = nullptr;
        try {
            manifest = fn_manifest();
        } catch (...) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Plugin threw exception in get_manifest: ") + entry.path().c_str());
            continue;
        }
        // Checked before create(): an incompatible plugin must not run at all.
        if (!manifest || manifest->plugin_api_version != ARISE_PLUGIN_API_VERSION) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Plugin API version mismatch: ") + entry.path().c_str());
            continue;
        }

        if (manifest->plugin_abi_version != ARISE_PLUGIN_ABI_VERSION) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Plugin ABI version mismatch: ") + entry.path().c_str());
            continue;
        }

        try {
            register_plugin(std::make_shared<PluginWrapper>(handle, manifest, logger_), entry.path());
        } catch (const std::exception& e) {
            logger_->log(LogLevel::error, "PluginManager", std::string("Failed to initialize wrapper: ") + e.what());
        }
    }
}

bool PluginManager::register_plugin(std::shared_ptr<PluginWrapper> wrapper, const std::filesystem::path& path) {
    const auto* manifest = wrapper->manifest();
    if (manifest->plugin_api_version != ARISE_PLUGIN_API_VERSION) {
        logger_->log(LogLevel::error, "PluginManager", std::string("Plugin API version mismatch: ") + path.c_str());
        return false;
    }
    if (manifest->plugin_abi_version != ARISE_PLUGIN_ABI_VERSION) {
        logger_->log(LogLevel::error, "PluginManager", std::string("Plugin ABI version mismatch: ") + path.c_str());
        return false;
    }
    const std::string uuid = manifest->plugin_uuid ? manifest->plugin_uuid : "";
    if (uuid.empty() || registry_by_uuid_.count(uuid)) {
        logger_->log(LogLevel::error, "PluginManager", "Invalid or duplicate plugin UUID: " + uuid);
        return false;
    }
    const std::string workload_type = manifest->supported_workload_type ? manifest->supported_workload_type : "";
    if (registry_.count(workload_type)) {
        logger_->log(LogLevel::error, "PluginManager", "Duplicate plugin for workload type: " + workload_type);
        return false;
    }
    registry_[workload_type] = wrapper;
    registry_by_uuid_[uuid] = std::move(wrapper);
    logger_->log(LogLevel::info, "PluginManager",
                 std::string("Discovered plugin: ") + manifest->plugin_name + " v" + manifest->plugin_version +
                 " (Workload: " + workload_type + (isolation_ ? ", isolated)" : ")"));
    return true;
}

std::vector<const ARISEPluginManifest*> PluginManager::list_plugins() const {
    std::vector<const ARISEPluginManifest*> manifests;
    for (const auto& pair : registry_) {
        manifests.push_back(pair.second->manifest());
    }
    return manifests;
}

std::shared_ptr<PluginWrapper> PluginManager::activate_plugin(const std::string& workload_type) {
    auto it = registry_.find(workload_type);
    if (it != registry_.end()) {
        if (it->second->initialize()) {
            logger_->log(LogLevel::info, "PluginManager", "Activated plugin for workload: " + workload_type);
            return it->second;
        } else {
            logger_->log(LogLevel::error, "PluginManager", "Failed to initialize selected plugin");
            return nullptr;
        }
    }
    logger_->log(LogLevel::error, "PluginManager", "No plugin found for workload_type: " + workload_type);
    return nullptr;
}

} // namespace wal
} // namespace arise
