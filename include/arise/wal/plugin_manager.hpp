#pragma once
#include "arise/wal/workload_plugin.hpp"
#include "arise/backend/workload_input.hpp"
#include "arise/phase1.hpp" // For Logger
#include "arise/wal/plugin_abi.h"
#include <string>
#include <vector>
#include <memory>
#include <map>
#include <optional>
#include <stdexcept>
#include <filesystem>

namespace arise {
namespace wal {

class PluginWrapper : public WorkloadPlugin {
public:
    PluginWrapper(std::shared_ptr<void> dl_handle, const ARISEPluginManifest* manifest, std::shared_ptr<Logger> logger);
    ~PluginWrapper() override;

    std::string plugin_name() const override;
    std::vector<MetricDef> declared_metrics() const override;
    StateGraph state_graph() const override;
    void register_actions(ActionRegistry& registry) override;
    void execute_action(const std::string& name, const std::any& arg) override;
    std::optional<bool> health_check() override;
    bool supports_restart() const override;
    std::vector<double> run_calibration_harness(const std::string& model_id, size_t sample_count) override;
    ResourceProfile resource_profile() const override;

    bool configure(const std::string& config_json) override;
    std::vector<std::string> supported_telemetry_keys() const override;
    std::map<std::string, std::string> default_qos_hints() const override;
    std::shared_ptr<arise::backend::IBackendEngine> create_backend(const std::string& backend_name) override;
    std::optional<arise::backend::WorkloadInputProvider> workload_input_provider();

    // Lifecycle
    bool initialize();
    // Optional hardware ownership hooks. A plugin that does not export them
    // is a valid non-hardware plugin and these calls are no-ops.
    bool acquire();
    bool start();
    bool pause();
    bool resume();
    bool stop();
    bool release();
    bool shutdown();

    const ARISEPluginManifest* manifest() const { return manifest_; }

private:
    std::shared_ptr<void> dl_handle_;
    const ARISEPluginManifest* manifest_ = nullptr;
    ARISEPluginHandle* instance_ = nullptr;
    std::shared_ptr<Logger> logger_;

    // Function pointers
    decltype(&arise_plugin_create) fn_create = nullptr;
    decltype(&arise_plugin_destroy) fn_destroy = nullptr;
    decltype(&arise_plugin_initialize) fn_initialize = nullptr;
    decltype(&arise_plugin_configure) fn_configure = nullptr;
    decltype(&arise_plugin_start) fn_start = nullptr;
    decltype(&arise_plugin_pause) fn_pause = nullptr;
    decltype(&arise_plugin_resume) fn_resume = nullptr;
    decltype(&arise_plugin_stop) fn_stop = nullptr;
    decltype(&arise_plugin_shutdown) fn_shutdown = nullptr;
    decltype(&arise_plugin_acquire) fn_acquire = nullptr;
    decltype(&arise_plugin_release) fn_release = nullptr;
    decltype(&arise_plugin_health_check) fn_health_check = nullptr;
    
    decltype(&arise_plugin_get_metrics) fn_get_metrics = nullptr;
    decltype(&arise_plugin_free_metrics) fn_free_metrics = nullptr;
    decltype(&arise_plugin_get_graph) fn_get_graph = nullptr;
    decltype(&arise_plugin_free_graph) fn_free_graph = nullptr;
    decltype(&arise_plugin_eval_escalation) fn_eval_esc = nullptr;
    decltype(&arise_plugin_eval_recovery) fn_eval_rec = nullptr;
    decltype(&arise_plugin_get_resources) fn_get_resources = nullptr;
    decltype(&arise_plugin_free_resources) fn_free_resources = nullptr;
    decltype(&arise_plugin_run_calibration_harness) fn_run_calibration_harness = nullptr;
    decltype(&arise_plugin_execute_action) fn_execute_action = nullptr;

    decltype(&arise_plugin_get_telemetry_keys) fn_get_telemetry_keys = nullptr;
    decltype(&arise_plugin_free_telemetry_keys) fn_free_telemetry_keys = nullptr;
    decltype(&arise_plugin_get_default_qos_hints) fn_get_qos_hints = nullptr;
    decltype(&arise_plugin_free_qos_hints) fn_free_qos_hints = nullptr;

    decltype(&arise_plugin_create_backend) fn_create_backend = nullptr;
    decltype(&arise_plugin_destroy_backend) fn_destroy_backend = nullptr;
    decltype(&arise_plugin_backend_load_model) fn_backend_load = nullptr;
    decltype(&arise_plugin_backend_unload_model) fn_backend_unload = nullptr;
    decltype(&arise_plugin_backend_infer) fn_backend_infer = nullptr;
    decltype(&arise_plugin_backend_get_output_count) fn_backend_get_output_count = nullptr;
    decltype(&arise_plugin_free_output) fn_free_output = nullptr;
    decltype(&arise_plugin_create_workload_inputs) fn_create_workload_inputs = nullptr;
    decltype(&arise_plugin_free_workload_inputs) fn_free_workload_inputs = nullptr;

    friend class PluginBackendWrapper;
};

class PluginManager {
public:
    explicit PluginManager(std::shared_ptr<Logger> logger);
    ~PluginManager();

    // Scan directory and load all valid .so plugins
    void discover_plugins(const std::string& directory_path);

    // Get loaded plugin manifests
    std::vector<const ARISEPluginManifest*> list_plugins() const;

    // Select and activate a plugin based on workload_type
    std::shared_ptr<PluginWrapper> activate_plugin(const std::string& workload_type);

private:
    bool verify_plugin_signature(const std::filesystem::path& plugin_path);

    std::shared_ptr<Logger> logger_;
    // dlopen handles removed, managed by std::shared_ptr<void>
    // Loaded plugins mapped by UUID
    std::map<std::string, std::shared_ptr<PluginWrapper>> registry_by_uuid_;
    // Loaded plugins mapped by workload_type
    std::map<std::string, std::shared_ptr<PluginWrapper>> registry_;
};

} // namespace wal
} // namespace arise
