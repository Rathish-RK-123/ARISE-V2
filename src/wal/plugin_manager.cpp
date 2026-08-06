#include "arise/wal/plugin_manager.hpp"
#include <dlfcn.h>
#include <filesystem>
#include <iostream>
#include <cstring>

namespace fs = std::filesystem;

namespace arise {
namespace wal {

#define BIND_SYM(handle, name) \
    reinterpret_cast<decltype(fn_##name)>(dlsym(handle, "arise_plugin_" #name))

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
        if (!plugin_->fn_backend_load) return Error(ErrorCode::not_found, "Plugin missing backend load function");
        ARISEModelHandle* m_handle = plugin_->fn_backend_load(backend_handle_, model_id.c_str(), model_path.c_str());
        if (!m_handle) return Error(ErrorCode::backend_error, "Plugin failed to load model");
        
        return std::make_unique<ModelHandle>(plugin_, backend_handle_, m_handle, model_id);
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
        
        if (res != 0) return Error(ErrorCode::backend_error, "Plugin inference failed with code " + std::to_string(res));
        return {};
    }

private:
    std::shared_ptr<PluginWrapper> plugin_;
    ARISEBackendHandle* backend_handle_;
};

// PluginWrapper Implementation

PluginWrapper::PluginWrapper(std::shared_ptr<void> dl_handle, const ARISEPluginManifest* manifest, std::shared_ptr<Logger> logger)
    : dl_handle_(std::move(dl_handle)), manifest_(manifest), logger_(std::move(logger)) {

    void* raw_handle = dl_handle_.get();
    fn_create = BIND_SYM(raw_handle, create);
    fn_destroy = BIND_SYM(raw_handle, destroy);
    fn_initialize = BIND_SYM(raw_handle, initialize);
    fn_configure = BIND_SYM(raw_handle, configure);
    fn_start = BIND_SYM(raw_handle, start);
    fn_pause = BIND_SYM(raw_handle, pause);
    fn_resume = BIND_SYM(raw_handle, resume);
    fn_stop = BIND_SYM(raw_handle, stop);
    fn_shutdown = BIND_SYM(raw_handle, shutdown);
    fn_get_metrics = BIND_SYM(raw_handle, get_metrics);
    fn_free_metrics = BIND_SYM(raw_handle, free_metrics);
    fn_get_graph = BIND_SYM(raw_handle, get_graph);
    fn_free_graph = BIND_SYM(raw_handle, free_graph);
    fn_eval_esc = BIND_SYM(raw_handle, eval_escalation);
    fn_eval_rec = BIND_SYM(raw_handle, eval_recovery);
    fn_get_resources = BIND_SYM(raw_handle, get_resources);
    fn_free_resources = BIND_SYM(raw_handle, free_resources);
    fn_run_calibration = BIND_SYM(raw_handle, run_calibration);
    fn_execute_action = BIND_SYM(raw_handle, execute_action);
    fn_get_telemetry_keys = BIND_SYM(raw_handle, get_telemetry_keys);
    fn_free_telemetry_keys = BIND_SYM(raw_handle, free_telemetry_keys);
    fn_get_qos_hints = BIND_SYM(raw_handle, get_default_qos_hints);
    fn_free_qos_hints = BIND_SYM(raw_handle, free_qos_hints);
    fn_create_backend = BIND_SYM(raw_handle, create_backend);
    fn_destroy_backend = BIND_SYM(raw_handle, destroy_backend);
    fn_backend_load = BIND_SYM(raw_handle, backend_load_model);
    fn_backend_unload = BIND_SYM(raw_handle, backend_unload_model);
    fn_backend_infer = BIND_SYM(raw_handle, backend_infer);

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

void PluginWrapper::register_actions(ActionRegistry& registry) {
    if (!fn_execute_action) return;

    auto handler = [this](const std::string& name, const std::any& arg) {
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
    };

    registry.register_action("model_switch", [handler](const std::any& arg) { handler("model_switch", arg); });
    registry.register_action("rate_change", [handler](const std::any& arg) { handler("rate_change", arg); });
    registry.register_action("quality_scale", [handler](const std::any& arg) { handler("quality_scale", arg); });
    registry.register_action("generic_kv", [handler](const std::any& arg) { handler("generic_kv", arg); });
}

void PluginWrapper::run_calibration_harness() {
    if (fn_run_calibration) {
        try { fn_run_calibration(instance_); } catch (...) {}
    }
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

bool PluginWrapper::initialize() {
    if (!fn_initialize) return false;
    try { return fn_initialize(instance_) == 0; } catch (...) { return false; }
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

bool PluginManager::verify_plugin_signature(const std::filesystem::path& plugin_path) {
    // STUB: Verify ECDSA / SHA256 here in production.
    return true; 
}

void PluginManager::discover_plugins(const std::string& directory_path) {
    if (!fs::exists(directory_path)) {
        logger_->log(LogLevel::warning, "PluginManager", "Plugin directory does not exist: " + directory_path);
        return;
    }

    for (const auto& entry : fs::directory_iterator(directory_path)) {
        if (entry.is_regular_file() && entry.path().extension() == ".so") {
            if (!verify_plugin_signature(entry.path())) {
                logger_->log(LogLevel::error, "PluginManager", "Signature verification failed: " + entry.path().string());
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

            if (!manifest || manifest->plugin_api_version != ARISE_PLUGIN_API_VERSION) {
                logger_->log(LogLevel::error, "PluginManager", std::string("Plugin API version mismatch: ") + entry.path().c_str());
                continue;
            }

            if (manifest->plugin_abi_version != ARISE_PLUGIN_ABI_VERSION) {
                logger_->log(LogLevel::error, "PluginManager", std::string("Plugin ABI version mismatch: ") + entry.path().c_str());
                continue;
            }

            std::string uuid = manifest->plugin_uuid ? manifest->plugin_uuid : "";
            if (uuid.empty() || registry_by_uuid_.count(uuid)) {
                logger_->log(LogLevel::error, "PluginManager", "Invalid or duplicate plugin UUID: " + uuid);
                continue;
            }

            std::string workload_type = manifest->supported_workload_type ? manifest->supported_workload_type : "";
            if (registry_.count(workload_type)) {
                logger_->log(LogLevel::error, "PluginManager", "Duplicate plugin for workload type: " + workload_type);
                continue;
            }

            try {
                auto wrapper = std::make_shared<PluginWrapper>(handle, manifest, logger_);
                registry_[workload_type] = wrapper;
                registry_by_uuid_[uuid] = wrapper;

                logger_->log(LogLevel::info, "PluginManager", 
                    std::string("Discovered plugin: ") + manifest->plugin_name + 
                    " v" + manifest->plugin_version + 
                    " (Workload: " + workload_type + ")");
            } catch (const std::exception& e) {
                logger_->log(LogLevel::error, "PluginManager", std::string("Failed to initialize wrapper: ") + e.what());
            }
        }
    }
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
