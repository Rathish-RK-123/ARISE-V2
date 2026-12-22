#if defined(__has_include)
#if __has_include(<malloc.h>)
#include <malloc.h>
#define ARISE_HAVE_MALLOC_TRIM 1
#endif
#endif
#include "arise/daemon.hpp"
#include "arise/fsm.hpp"
#include "arise/safety.hpp"
#include "arise/contract.hpp"
#include "arise/telemetry.hpp"
#include "arise/calibration.hpp"
#include "arise/backend/inference_manager.hpp"
// Removed hardcoded ONNX engine include
#include "arise/policy_engine.hpp"
#include "arise/action_executor.hpp"
#ifdef HAS_OPENCV
#include "arise/camera_pipeline.hpp"
#endif
#include "arise/ina219_provider.hpp"
#include "arise/linux_sensor_provider.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/workload_lifecycle.hpp"
#include "arise/branding/banner.hpp"

#include <limits>
#include <atomic>
#include <chrono>
#include <algorithm>
#include <csignal>
#include <unistd.h>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <filesystem>
#include <iostream>
#include <optional>
#include <string_view>
#include <thread>

namespace {
    std::atomic<bool> g_shutdown_requested{false};
    std::atomic<bool> g_activation_requested{false};
    std::atomic<bool> g_deactivation_requested{false};
    std::atomic<int> g_exit_code{EXIT_SUCCESS};

    std::string json_escape(const std::string_view value) {
        std::string escaped;
        escaped.reserve(value.size());
        for (const char character : value) {
            if (character == '"' || character == '\\') escaped.push_back('\\');
            escaped.push_back(character);
        }
        return escaped;
    }

    bool write_lifecycle_status(const std::string& run_dir, const arise::WorkloadLifecycleState state,
                                const arise::QoSContract& contract, const std::string& degraded_reason = {}) {
        std::error_code error;
        std::filesystem::create_directories(run_dir, error);
        std::ofstream status(run_dir + "/status.json", std::ios::trunc);
        if (!status.is_open()) return false;
        status << "{\n"
               << "  \"lifecycle_state\": \"" << arise::to_string(state) << "\",\n"
               << "  \"workload_type\": \"" << json_escape(contract.workload_type) << "\",\n"
               << "  \"autostart\": " << (contract.autostart ? "true" : "false") << ",\n"
               << "  \"active\": " << (state == arise::WorkloadLifecycleState::Active ? "true" : "false") << ",\n"
               << "  \"health_state\": \"" << (degraded_reason.empty() ? "HEALTHY" : "DEGRADED") << "\",\n"
               << "  \"degraded_reason\": \"" << json_escape(degraded_reason) << "\"\n"
               << "}\n";
        return status.good();
    }
}

extern "C" void arise_signal_handler(const int signal) {
    if (signal == SIGUSR1) {
        g_activation_requested.store(true, std::memory_order_relaxed);
        return;
    }
    if (signal == SIGUSR2) {
        g_deactivation_requested.store(true, std::memory_order_relaxed);
        return;
    }
    g_shutdown_requested.store(true, std::memory_order_relaxed);
}

class CompositeSensorProvider : public arise::ISensorProvider {
public:
    CompositeSensorProvider() {
        linux_provider_ = std::make_unique<arise::LinuxSensorProvider>();
        ina219_provider_ = std::make_unique<arise::INA219Provider>();
    }
    std::optional<double> read_temperature() override { return linux_provider_->read_temperature(); }
    std::optional<double> read_power() override {
        auto power = ina219_provider_->read_power();
        if (power) return power;
        return linux_provider_->read_power();
    }
    std::optional<double> read_cpu_freq() override { return linux_provider_->read_cpu_freq(); }
    std::optional<bool> read_throttle_status() override { return linux_provider_->read_throttle_status(); }
    std::string get_metadata() const override {
        return linux_provider_->get_metadata() + " + " + ina219_provider_->get_metadata();
    }
private:
    std::unique_ptr<arise::LinuxSensorProvider> linux_provider_;
    std::unique_ptr<arise::INA219Provider> ina219_provider_;
};

#ifndef ARISE_DEFAULT_CONFIG_DIR
#define ARISE_DEFAULT_CONFIG_DIR "/etc/arise"
#endif

#ifndef ARISE_DEFAULT_PLUGIN_DIR
#define ARISE_DEFAULT_PLUGIN_DIR "/usr/lib/arise/plugins"
#endif

std::string resolve_daemon_config_path(int argc, char** argv) {
    if (argc > 1 && argv[1] != nullptr && argv[1][0] != '\0') {
        return argv[1];
    }
    if (const char* env_config = std::getenv("ARISE_CONFIG_FILE"); env_config != nullptr && *env_config != '\0') {
        return env_config;
    }
    if (const char* env_dir = std::getenv("ARISE_CONFIG_DIR"); env_dir != nullptr && *env_dir != '\0') {
        auto candidate = std::filesystem::path(env_dir) / "arise.yaml";
        if (std::filesystem::exists(candidate)) return candidate.string();
    }
    std::filesystem::path default_path = std::filesystem::path(ARISE_DEFAULT_CONFIG_DIR) / "arise.yaml";
    if (std::filesystem::exists(default_path)) {
        return default_path.string();
    }
    if (std::filesystem::exists("./configs/arise.yaml")) {
        return "./configs/arise.yaml";
    }
    if (std::filesystem::exists("./arise.yaml")) {
        return "./arise.yaml";
    }
    return default_path.string();
}

std::string resolve_daemon_plugin_dir() {
    if (const char* env_dir = std::getenv("ARISE_PLUGIN_DIR"); env_dir != nullptr && *env_dir != '\0') {
        return env_dir;
    }
    if (std::filesystem::exists(ARISE_DEFAULT_PLUGIN_DIR)) {
        return ARISE_DEFAULT_PLUGIN_DIR;
    }
    if (std::filesystem::exists("./build")) {
        return "./build";
    }
    return ".";
}

struct ActivationCancelled {};

int main(int argc, char** argv) {
    std::signal(SIGINT, arise_signal_handler);
    std::signal(SIGTERM, arise_signal_handler);
    std::signal(SIGQUIT, arise_signal_handler);
    std::signal(SIGUSR1, arise_signal_handler);
    std::signal(SIGUSR2, arise_signal_handler);

    const std::string config_path = resolve_daemon_config_path(argc, argv);

    // Interactive terminals only, so service logs and pipes are unchanged.
    if (arise::branding::startup_banner_enabled(STDOUT_FILENO)) {
        auto hardware = arise::branding::detect_hardware();
        auto options = arise::branding::terminal_options(STDOUT_FILENO);
        options.accelerator = hardware.accelerator;
        auto rows = arise::branding::build_info();
        rows.insert(rows.end(), hardware.rows.begin(), hardware.rows.end());
        std::cout << arise::branding::render(options, rows) << std::flush;
    }

    auto daemon = std::make_unique<arise::Daemon>();
    auto logger = daemon->get_logger();
    auto daemon_bus = daemon->get_event_bus();

    std::string run_dir = "/run/arise";
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    } else if (!std::filesystem::exists(run_dir) && std::filesystem::exists("/tmp/arise")) {
        run_dir = "/tmp/arise";
    }
    std::string last_exit_code_path = run_dir + "/last_exit_code";
    if (std::filesystem::exists(last_exit_code_path)) {
        std::ifstream f(last_exit_code_path);
        int last_code = 0;
        if (f >> last_code && last_code == arise::SafetyLayer::EXIT_CODE_SHUTDOWN) {
            logger->log(arise::LogLevel::warning, "main", "Previous thermal shutdown marker " + last_exit_code_path + " (exit code 100) found at startup. Please check hardware.");
        }
    }
    logger->log(arise::LogLevel::info, "main", "ARISE edge daemon starting with configuration: " + config_path);

    try {
        // A model that is not installed must not stop the daemon from arming:
        // nothing loads it until a workload is activated. Missing files are
        // reported here, and activation re-checks them and fails explicitly.
        auto contract = arise::ContractParser::parse(config_path, arise::ModelFileCheck::deferred);
        for (const auto& missing : contract.missing_models) {
            logger->log(arise::LogLevel::warning, "main",
                        "Model not installed (workload cannot be activated until it is): " + missing);
        }
        
        auto sub = daemon_bus->subscribe([&](arise::DaemonEvent const& event) {
            if (event.type == arise::DaemonEvent::Type::Shutdown) {
                g_exit_code.store(arise::SafetyLayer::EXIT_CODE_SHUTDOWN, std::memory_order_relaxed);
                g_shutdown_requested.store(true, std::memory_order_relaxed);
            } else if (event.type == arise::DaemonEvent::Type::FatalError || event.type == arise::DaemonEvent::Type::Stop) {
                if (event.type == arise::DaemonEvent::Type::FatalError) {
                    int expected = EXIT_SUCCESS;  // do not overwrite a thermal shutdown code
                    g_exit_code.compare_exchange_strong(expected, EXIT_FAILURE);
                }
                g_shutdown_requested.store(true, std::memory_order_relaxed);
            }
        });

        arise::wal::PluginManager plugin_manager(logger);
        std::string plugin_dir = resolve_daemon_plugin_dir();
        bool isolate = contract.isolate_plugin;
        if (const char* mode = std::getenv("ARISE_PLUGIN_ISOLATION"); mode != nullptr && *mode != '\0') {
            isolate = std::string_view(mode) == "process";
        }
        if (isolate) {
            arise::wal::IsolationOptions isolation;
            isolation.inference_timeout = std::chrono::milliseconds(contract.recovery.inference_timeout_ms);
            isolation.load_timeout = std::max(isolation.load_timeout, isolation.inference_timeout);
            plugin_manager.isolate(isolation);
        }
        plugin_manager.discover_plugins(plugin_dir);

        auto plugin = plugin_manager.activate_plugin(contract.workload_type);
        if (!plugin) {
            throw std::runtime_error("No valid plugin found for workload_type: " + contract.workload_type + " in searched directories");
        }
        const char* input_config = std::getenv("ARISE_WORKLOAD_INPUT_CONFIG");
        const std::string input_config_str = input_config != nullptr ? input_config : "";
        if (!plugin->configure(input_config_str)) {
            throw std::runtime_error("Selected plugin failed configuration check");
        }
        auto workload_input_provider = plugin->workload_input_provider();
        if (!workload_input_provider) {
            throw std::runtime_error("Selected plugin does not provide a workload-owned input contract");
        }

        arise::WorkloadLifecycle lifecycle;
        if (!lifecycle.arm()) {
            throw std::runtime_error("Workload lifecycle failed to transition from UNLOADED to ARMED");
        }
        if (!write_lifecycle_status(run_dir, lifecycle.state(), contract)) {
            logger->log(arise::LogLevel::warning, "main", "Unable to write ARMED workload status to " + run_dir);
        }
        logger->log(arise::LogLevel::info, "main",
                    "Workload ARMED: contract and plugin are validated; no device, model, calibration, or inference resource has been acquired");

        std::unique_ptr<arise::SafetyLayer> safety;
        std::shared_ptr<arise::TelemetryEngine> telemetry;
        std::unique_ptr<arise::ActionExecutor> action_executor;

        // One fault history for the whole daemon; retry state for activation.
        auto faults = std::make_shared<arise::diagnostics::FaultManager>(logger, arise::diagnostics::default_history_path());
        std::atomic<bool> workload_unavailable{false};
        auto unavailable_sub = daemon_bus->subscribe([&](arise::DaemonEvent const& event) {
            if (event.type == arise::DaemonEvent::Type::WorkloadUnavailable) workload_unavailable = true;
        });
        int activation_attempts = 0;
        std::optional<std::chrono::steady_clock::time_point> activation_retry_at;

        // How long an inference already running may delay a release or shutdown
        // before an isolated plugin's worker is killed.
        std::chrono::milliseconds release_grace{10000};
        if (const char* grace = std::getenv("ARISE_RELEASE_GRACE_MS"); grace != nullptr && *grace != '\0') {
            release_grace = std::chrono::milliseconds(std::max(0L, std::strtol(grace, nullptr, 10)));
        }

        const auto activate_workload = [&]() {
            if (!lifecycle.activate()) {
                throw std::runtime_error("Workload activation requested outside the ARMED lifecycle state");
            }
            logger->log(arise::LogLevel::info, "main", "Explicit activation accepted; entering ACTIVE workload lifecycle state");

            workload_unavailable = false;  // never carry a verdict into a new activation
            // Every side effect below is deliberately after the ACTIVE transition.
            // acquire()/release() are optional ABI hooks: non-hardware
            // workloads use no-op ownership hooks, while CV and future device
            // plugins expose an explicit, independently verifiable boundary.
            bool plugin_acquired = false;
            try {
                arise::ContractParser::require_models_present(contract);
                if (!plugin->acquire()) {
                    throw std::runtime_error("Selected plugin failed to acquire its ACTIVE workload resources");
                }
                plugin_acquired = true;
                if (!plugin->start()) {
                    throw std::runtime_error("Selected plugin failed to start its ACTIVE workload");
                }

            auto sensor_provider = std::make_unique<CompositeSensorProvider>();
            auto sensor_ptr = sensor_provider.get();
            telemetry = std::make_shared<arise::TelemetryEngine>(std::move(sensor_provider), logger);
            telemetry->start();
            safety = std::make_unique<arise::SafetyLayer>(daemon_bus, logger);
            safety->start();

            const char* backend_name = "ONNX";
            if (!contract.models.empty() && !contract.models.front().backend.empty()) {
                backend_name = contract.models.front().backend.c_str();
            }
            auto backend_engine = plugin->create_backend(backend_name);
            if (!backend_engine) {
                throw std::runtime_error(std::string("Plugin failed to create backend engine: ") + backend_name);
            }

            auto inference_manager = std::make_shared<arise::backend::InferenceManager>(backend_engine, logger);
            const auto init_res = inference_manager->initialize(contract);
            if (!init_res) {
                throw std::runtime_error(std::string("Inference manager init failed: ") + init_res.error().what());
            }

            std::shared_ptr<CameraPipeline> camera = nullptr;
            // With recovery on, a calibration failure fails this activation
            // instead of ending the daemon.
            auto calibration_bus = daemon_bus;
            std::atomic<bool> calibration_failed{false};
            arise::EventBus<arise::DaemonEvent>::Subscription calibration_sub;
            if (contract.recovery.enabled) {
                calibration_bus = std::make_shared<arise::EventBus<arise::DaemonEvent>>();
                calibration_sub = calibration_bus->subscribe([&](const arise::DaemonEvent& event) {
                    if (event.type == arise::DaemonEvent::Type::FatalError) calibration_failed = true;
                });
            }
            arise::CalibrationModule calibration(contract, logger, calibration_bus);
            for (const auto& m : contract.models) {
                calibration.set_inference_fn(m.id, [&, m_spec = m]() -> double {
                    inference_manager->switch_model(m_spec.id);
                    auto inputs = (*workload_input_provider)(m_spec);
                    if (!inputs) throw std::runtime_error(std::string("Workload input acquisition failed during calibration: ") + inputs.error().what());

                    const auto start = std::chrono::steady_clock::now();
                    auto submitted = inference_manager->submit_async(std::move(inputs.value()));
                    if (!submitted) throw std::runtime_error(std::string("Inference submission failed during calibration: ") + submitted.error().what());
                    auto result = inference_manager->wait_request(submitted.value(), std::chrono::seconds(30));
                    const auto end = std::chrono::steady_clock::now();
                    if (!result || result.value().status != arise::backend::InferenceStatus::Completed) {
                        throw std::runtime_error("Inference failed during calibration for model " + m_spec.id);
                    }
                    return std::chrono::duration<double, std::milli>(end - start).count();
                });

                calibration.set_switch_fn(m.id, [&, m_id = m.id]() -> double {
                    const auto start = std::chrono::steady_clock::now();
                    inference_manager->switch_model(m_id);
                    const auto end = std::chrono::steady_clock::now();
                    return std::chrono::duration<double, std::micro>(end - start).count();
                });
            }

            // Only real sensors are read; nothing is substituted when one is
            // absent. No stress load generator exists, so no thermal step test
            // is run and the policy uses its default RC parameters.
            if (sensor_ptr->read_power()) {
                calibration.set_power_reader([sensor_ptr]() -> double {
                    return sensor_ptr->read_power().value_or(std::numeric_limits<double>::quiet_NaN());
                });
            } else {
                logger->log(arise::LogLevel::warning, "main", "No power sensor: power is not measured and max_power_w is not checked");
            }
            calibration.calibrate();
            while (!calibration.wait_for_calibration_for(std::chrono::milliseconds(100))) {
                if (g_shutdown_requested.load(std::memory_order_relaxed) ||
                    g_deactivation_requested.load(std::memory_order_acquire)) {
                    calibration.cancel();
                    plugin->interrupt(release_grace);
                }
            }
            if (calibration.cancelled()) {
                throw ActivationCancelled{};
            }
            if (g_shutdown_requested.load(std::memory_order_relaxed) || calibration_failed.load()) {
                throw std::runtime_error("Calibration stopped because the workload input contract or real inference failed");
            }

            auto fsm = std::make_shared<arise::MissionFSM>(std::make_shared<arise::EventBus<arise::FSMEvent>>(), logger, plugin->state_graph());
            auto policy_engine = std::make_shared<arise::PolicyEngine>(contract, calibration.profiles(), calibration.rc_params(), fsm, logger);
            auto inference_bus = std::make_shared<arise::EventBus<arise::InferenceEvent>>();
            std::optional<arise::ResourceControlBinding> resource_control;
            if (const char* enforcement = std::getenv("ARISE_RESOURCE_ENFORCEMENT");
                enforcement != nullptr && std::string_view(enforcement) == "required") {
                auto arbiter = std::make_shared<arise::arbiter::ResourceArbiter>();
                arise::arbiter::WorkloadTenant tenant;
                tenant.id = "arised";
                tenant.type = "generic";
                tenant.priority = 10;
                // The daemon hosts one workload: allow it the whole machine
                // and let thermal states take fractions of that.
                tenant.full_cpu_quota_us = static_cast<int>(std::max(1U, std::thread::hardware_concurrency())) * 100000;
                tenant.assigned_cpu_quota_us = tenant.full_cpu_quota_us;
                resource_control = arise::ResourceControlBinding{std::move(arbiter), std::move(tenant)};
            } else {
                logger->log(arise::LogLevel::warning, "main",
                            "Kernel resource enforcement is not configured; status will report it as unavailable");
            }
            action_executor = std::make_unique<arise::ActionExecutor>(
                daemon_bus, inference_bus, logger, policy_engine, inference_manager, telemetry, camera, plugin,
                *workload_input_provider, std::move(resource_control));
            if (contract.predictive.enabled) {
                action_executor->enable_prediction(std::make_shared<arise::predictive::PredictiveManager>(
                    contract.predictive, faults, contract.workload_type, run_dir + "/predictive.json",
                    std::thread::hardware_concurrency(), [plugin] { return plugin->worker_pid(); }));
            }
            if (contract.recovery.enabled) {
                const std::string name = backend_name;
                const auto reload = [&plugin, &contract, inference_manager, name]() -> arise::Result<void> {
                    inference_manager->unload();  // free the old backend first
                    auto engine = plugin->create_backend(name);
                    if (!engine) return arise::Error(arise::ErrorCode::io_failure, "plugin created no backend");
                    return inference_manager->reload(std::move(engine), contract);
                };
                arise::ActionExecutor::RecoveryHooks hooks;
                hooks.restart_backend = reload;
                if (plugin->supports_restart()) {
                    hooks.restart_workload = [&plugin, inference_manager, reload]() -> arise::Result<void> {
                        inference_manager->unload();
                        if (!plugin->stop() || !plugin->release() || !plugin->acquire() || !plugin->start()) {
                            return arise::Error(arise::ErrorCode::io_failure, "plugin restart failed");
                        }
                        return reload();
                    };
                }
                hooks.health = [&plugin]() -> std::optional<std::string> {
                    if (plugin->health_check() == std::optional<bool>(false)) return "plugin reports unhealthy";
                    return std::nullopt;
                };
                action_executor->enable_recovery(contract.recovery, faults, contract.workload_type, std::move(hooks));
            }
            if (!action_executor->start() && contract.recovery.enabled) {
                throw std::runtime_error("Resource control could not be established: " + action_executor->resource_control_error());
            }
                // The executor owns status.json once it has inferred; do not
                // overwrite a richer report it may already have written.
                if (!std::filesystem::exists(run_dir + "/status.json") || action_executor->get_inference_count() == 0) {
                    if (!write_lifecycle_status(run_dir, lifecycle.state(), contract)) {
                        logger->log(arise::LogLevel::warning, "main", "Unable to write ACTIVE workload status to " + run_dir);
                    }
                }
                if (faults->open_fault(arise::diagnostics::FaultCode::ActivationFailure, contract.workload_type)) {
                    faults->record_event("recovery_verified", arise::diagnostics::FaultCode::ActivationFailure,
                                         contract.workload_type, "activation succeeded", activation_attempts);
                    faults->set_resolution(arise::diagnostics::FaultCode::ActivationFailure, contract.workload_type,
                                           arise::diagnostics::Resolution::Resolved);
                }
                activation_attempts = 0;
            } catch (...) {
                // A failure after device acquisition must never strand a
                // camera, model worker, or telemetry thread while the daemon
                // falls back to ARMED or exits.
                if (action_executor) {
                    action_executor->stop();
                    action_executor.reset();
                }
                if (telemetry) {
                    telemetry->stop();
                    telemetry.reset();
                }
                if (safety) {
                    safety->stop();
                    safety.reset();
                }
                if (plugin_acquired) {
                    plugin->stop();
                    plugin->release();
                }
                if (!lifecycle.deactivate()) {
                    logger->log(arise::LogLevel::critical, "main",
                                "ACTIVE lifecycle rollback failed after activation error");
                }
                write_lifecycle_status(run_dir, lifecycle.state(), contract);
                try {
                    throw;
                } catch (const ActivationCancelled&) {
                    g_deactivation_requested.store(false, std::memory_order_release);
                    logger->log(arise::LogLevel::info, "main", "Activation cancelled during calibration; workload remains ARMED");
                } catch (const std::exception& e) {
                    if (!contract.recovery.enabled || g_shutdown_requested.load(std::memory_order_relaxed)) throw;
                    using arise::diagnostics::FaultCode;
                    const std::string reason = e.what();
                    if (reason.find("acquire") != std::string::npos || reason.find("Resource") != std::string::npos ||
                        reason.find("start its ACTIVE") != std::string::npos) {
                        faults->signal(arise::diagnostics::Signal::ActivationResourceError, reason);
                    }
                    faults->raise(FaultCode::ActivationFailure, contract.workload_type, "lifecycle", reason);
                    if (++activation_attempts <= contract.recovery.max_activation_retries) {
                        const auto delay = std::chrono::milliseconds(std::min<long long>(
                            static_cast<long long>(contract.recovery.backoff_initial_ms) << (activation_attempts - 1),
                            contract.recovery.backoff_max_ms));
                        activation_retry_at = std::chrono::steady_clock::now() + delay;
                        faults->record_event("activation_retry_planned", FaultCode::ActivationFailure,
                                             contract.workload_type, std::to_string(delay.count()) + " ms", activation_attempts);
                    } else {
                        faults->record_event("recovery_abandoned", FaultCode::ActivationFailure, contract.workload_type,
                                             "activation retries exhausted", activation_attempts - 1);
                        faults->set_resolution(FaultCode::ActivationFailure, contract.workload_type,
                                               arise::diagnostics::Resolution::Unresolved);
                        write_lifecycle_status(run_dir, lifecycle.state(), contract, "activation failed: " + std::string(e.what()));
                    }
                    return;
                }
                return;
            }
        };

        const auto release_workload = [&]() {
            if (lifecycle.state() != arise::WorkloadLifecycleState::Active) {
                throw std::runtime_error("Workload release requested outside the ACTIVE lifecycle state");
            }
            logger->log(arise::LogLevel::info, "main", "Explicit deactivation accepted; releasing ACTIVE workload resources");

            // Stop the producer loop before invalidating model handles. The
            // ActionExecutor join makes destruction of its InferenceManager
            // deterministic; that destroys model handles before the backend.
            plugin->interrupt(release_grace);
            if (action_executor) {
                action_executor->stop();
                action_executor.reset();
            }
            if (telemetry) {
                telemetry->stop();
                telemetry.reset();
            }
            if (safety) {
                safety->stop();
                safety.reset();
            }
            const bool stopped = plugin->stop();
            const bool released = plugin->release();
#ifdef ARISE_HAVE_MALLOC_TRIM
            // glibc keeps freed memory in per-thread arenas, which made ARMED
            // memory climb with every activation. Hand it back to the kernel.
            ::malloc_trim(0);
#endif
            faults->close_workload(contract.workload_type);
            if (!stopped || !released) {
                faults->raise(arise::diagnostics::FaultCode::ReleaseFailure, contract.workload_type, "plugin",
                              !stopped ? "stop failed" : "release failed");
            }
            if (!lifecycle.deactivate()) {
                throw std::runtime_error("Workload lifecycle failed to transition from ACTIVE to ARMED");
            }
            if (!write_lifecycle_status(run_dir, lifecycle.state(), contract)) {
                logger->log(arise::LogLevel::warning, "main", "Unable to write ARMED workload status after resource release to " + run_dir);
            }
            logger->log(arise::LogLevel::info, "main",
                        "Workload ARMED: ACTIVE resources have been released; explicit activation is required to resume");
            if (!stopped || !released) {
                throw std::runtime_error("Selected plugin failed to release its ACTIVE workload resources");
            }
        };

        if (contract.autostart) {
            logger->log(arise::LogLevel::info, "main", "Contract autostart=true; scheduling explicit activation");
            g_activation_requested.store(true, std::memory_order_release);
        } else {
            logger->log(arise::LogLevel::info, "main",
                        "Contract autostart=false; workload remains ARMED until SIGUSR1 (systemctl kill -s USR1 arised)");
        }

        while (!g_shutdown_requested.load(std::memory_order_relaxed)) {
            if (lifecycle.state() == arise::WorkloadLifecycleState::Active &&
                g_deactivation_requested.exchange(false, std::memory_order_acq_rel)) {
                release_workload();
            }
            if (lifecycle.state() == arise::WorkloadLifecycleState::Active && workload_unavailable.exchange(false)) {
                // Safe degraded operation: give the resources back, keep the
                // daemon up, and wait for an explicit activation.
                release_workload();
                write_lifecycle_status(run_dir, lifecycle.state(), contract,
                                       "recovery failed; see " + faults->history_path().string());
                logger->log(arise::LogLevel::critical, "main",
                            "Workload unavailable after failed recovery; SIGUSR1 is required to try again");
            }
            if (lifecycle.state() == arise::WorkloadLifecycleState::Armed) {
                // A stop request received before activation is intentionally a
                // no-op, rather than a deferred stop of a future activation.
                // It does cancel a pending automatic activation retry.
                if (g_deactivation_requested.exchange(false, std::memory_order_acq_rel)) activation_retry_at.reset();
            }
            if (lifecycle.state() == arise::WorkloadLifecycleState::Armed) {
                const bool requested = g_activation_requested.exchange(false, std::memory_order_acq_rel);
                const bool retry_due = activation_retry_at && std::chrono::steady_clock::now() >= *activation_retry_at;
                if (requested) activation_attempts = 0;
                if (requested || retry_due) {
                    activation_retry_at.reset();
                    activate_workload();
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        if (lifecycle.state() == arise::WorkloadLifecycleState::Active) {
            release_workload();
        }
        plugin->shutdown();

        logger->log(arise::LogLevel::info, "main", "ARISE edge daemon exiting gracefully");

    } catch (const std::exception& e) {
        std::cerr << "Fatal exception: " << e.what() << "\n";
        logger->log(arise::LogLevel::critical, "main", std::string("Fatal exception: ") + e.what());
        return EXIT_FAILURE;
    }
    int exit_code = g_exit_code.load(std::memory_order_relaxed);
    run_dir = "/run/arise";
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    }
    std::error_code ec;
    std::filesystem::create_directories(run_dir, ec);
    std::ofstream exit_file(run_dir + "/last_exit_code");
    if (exit_file.is_open()) {
        exit_file << exit_code << "\n";
    }
    return exit_code;
}
