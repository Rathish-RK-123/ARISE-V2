#include "arise/action_executor.hpp"
#include "arise/wal/workload_plugin.hpp"
#include "arise/hardware/accelerator_inventory.hpp"
#include "arise/observability.hpp"
#include <algorithm>
#include <filesystem>
#include <limits>
#include <fstream>
#include <unistd.h>
#ifdef HAS_OPENCV
#include "arise/camera_pipeline.hpp"
#endif

namespace arise {
namespace {
std::string json_escape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size());
    for (const char character : value) {
        if (character == '"' || character == '\\') escaped.push_back('\\');
        escaped.push_back(character);
    }
    return escaped;
}
// Loop rate is at most 5 Hz; a degraded state must run clearly below that.
constexpr double kDegradedMaxRate = 2.5;
// Rate used while the temperature sensor cannot be trusted.
constexpr double kSensorFaultRate = 1.0;

std::string diagnostics_path() {
    if (const char* env = std::getenv("ARISE_DIAGNOSTICS_PATH")) return env;
    return "/var/lib/arise/diagnostics.jsonl";
}
} // namespace

ActionExecutor::ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                               std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                               std::shared_ptr<Logger> logger,
                               std::shared_ptr<PolicyEngine> policy_engine,
                               std::shared_ptr<backend::InferenceManager> inference_manager,
                               std::shared_ptr<TelemetryEngine> telemetry,
                               std::shared_ptr<CameraPipeline> camera,
                               std::shared_ptr<wal::WorkloadPlugin> plugin,
                               backend::WorkloadInputProvider workload_input_provider,
                               std::optional<ResourceControlBinding> resource_control)
    : daemon_bus_(std::move(daemon_bus)),
      inference_bus_(std::move(inference_bus)),
      logger_(std::move(logger)),
      policy_engine_(std::move(policy_engine)),
      inference_manager_(std::move(inference_manager)),
      telemetry_(std::move(telemetry)),
      camera_(std::move(camera)),
      plugin_(std::move(plugin)),
      workload_input_provider_(std::move(workload_input_provider)),
      resource_control_(std::move(resource_control)) {
    
    if (plugin_) {
        plugin_->register_actions(action_registry_);
    }

    stop_sub_ = daemon_bus_->subscribe([this](const DaemonEvent& e) {
        if (e.type == DaemonEvent::Type::Stop || e.type == DaemonEvent::Type::Shutdown || e.type == DaemonEvent::Type::FatalError) {
            request_halt();
        }
    });
}

ActionExecutor::ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                               std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                               std::shared_ptr<Logger> logger,
                               std::shared_ptr<PolicyEngine> policy_engine,
                               std::shared_ptr<backend::InferenceManager> inference_manager,
                               std::shared_ptr<TelemetryEngine> telemetry,
                               std::shared_ptr<CameraPipeline> camera,
                               std::shared_ptr<wal::WorkloadPlugin> plugin,
                               std::optional<ResourceControlBinding> resource_control)
    : ActionExecutor(std::move(daemon_bus), std::move(inference_bus), std::move(logger),
                     std::move(policy_engine), std::move(inference_manager), std::move(telemetry),
                     std::move(camera), std::move(plugin), nullptr, std::move(resource_control)) {}

ActionExecutor::~ActionExecutor() {
    stop();
}

void ActionExecutor::start() {
    if (running_.exchange(true)) return;
    if (!workload_input_provider_) {
        running_.store(false, std::memory_order_release);
        logger_->log(LogLevel::critical, "ActionExecutor", "No workload-owned input provider is configured");
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
        return;
    }
    if (!initialize_resource_control()) {
        running_.store(false, std::memory_order_release);
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
        return;
    }
    halt_requested_.store(false);
    // Plugin instances outlive the executor; clear any earlier degradation.
    if (plugin_) plugin_->execute_action("RESTORE_NOMINAL", 0.0F);
    logger_->log(LogLevel::info, "ActionExecutor", "Starting execution loop");
    executor_thread_ = std::jthread(&ActionExecutor::execution_loop, this);
}

std::string ActionExecutor::resource_control_error() const {
    std::lock_guard lock(resource_control_mutex_);
    return resource_control_error_;
}

bool ActionExecutor::initialize_resource_control() {
    if (!resource_control_) return true;
    auto tenant = resource_control_->tenant;
    tenant.pid = static_cast<int>(::getpid());
    const auto registered = resource_control_->arbiter->register_tenant(std::move(tenant));
    if (registered) {
        resource_control_enforced_.store(true, std::memory_order_release);
        return true;
    }
    {
        std::lock_guard lock(resource_control_mutex_);
        resource_control_error_ = registered.error().message;
    }
    logger_->log(LogLevel::critical, "ActionExecutor", "Resource-control registration failed: " + registered.error().message);
    return false;
}

bool ActionExecutor::apply_resource_control(const double temperature_c, const double power_w) {
    if (!resource_control_) return true;
    const auto applied = resource_control_->arbiter->arbitrate(temperature_c, power_w);
    if (applied) {
        resource_control_enforced_.store(true, std::memory_order_release);
        return true;
    }
    resource_control_enforced_.store(false, std::memory_order_release);
    {
        std::lock_guard lock(resource_control_mutex_);
        resource_control_error_ = applied.error().message;
    }
    logger_->log(LogLevel::critical, "ActionExecutor", "Resource-control enforcement failed: " + applied.error().message);
    return false;
}

void ActionExecutor::request_halt() {
    halt_requested_.store(true);
    wait_cv_.notify_all();
}

void ActionExecutor::enter_state(const std::string& state, const std::optional<double> target_rate) {
    if (state == adaptation_state_) return;
    auto& obs = arise::observability::ObservabilityManager::instance();
    if (state == "NOMINAL") {
        obs.record_recovery();
        if (plugin_) plugin_->execute_action("RESTORE_NOMINAL", 0.0F);
    } else {
        obs.record_adaptation();
        // Head room so a plugin-side rate limit does not reject a jittery loop.
        if (plugin_) plugin_->execute_action(state, static_cast<float>(target_rate.value_or(kDegradedMaxRate) * 1.25));
    }
    logger_->log(LogLevel::info, "ActionExecutor", "Adaptation: " + adaptation_state_ + " -> " + state +
                 (target_rate ? " at " + std::to_string(*target_rate) + " Hz" : std::string()));
    adaptation_state_ = state;
}

void ActionExecutor::check_sensor_health(const TelemetrySnapshot& snap) {
    if (snap.sequence == 0 || snap.sequence == last_sample_) return;
    last_sample_ = snap.sequence;
    const std::optional<double> temperature = snap.has_temperature ? std::optional<double>(snap.current_temp_c) : std::nullopt;
    const auto record = sensor_monitor_.observe(temperature, std::chrono::steady_clock::now());
    if (!record) return;
    const std::string response = record->raised ? "rate_limited_to_1hz_policy_held" : "policy_resumed";
    logger_->log(record->raised ? LogLevel::critical : LogLevel::info, "Diagnostics",
                 std::string(diagnostics::to_string(record->fault)) + (record->raised ? " raised" : " cleared") +
                 " confidence=" + std::to_string(record->confidence) + " response=" + response);
    if (!diagnostics::append_record(diagnostics_path(), *record, response)) {
        logger_->log(LogLevel::error, "Diagnostics", "Unable to write diagnostic record to " + diagnostics_path());
    }
}

void ActionExecutor::stop() {
    if (running_.exchange(false)) {
        if (executor_thread_.joinable()) {
            executor_thread_.request_stop();
            wait_cv_.notify_all();
            executor_thread_.join();
        }
        if (resource_control_) {
            const auto tenant_id = resource_control_->tenant.id;
            if (const auto detached = resource_control_->arbiter->detach_process(tenant_id, static_cast<int>(::getpid())); !detached) {
                logger_->log(LogLevel::error, "ActionExecutor", "Resource-control detach failed: " + detached.error().message);
            }
            if (const auto removed = resource_control_->arbiter->unregister_tenant(tenant_id); !removed) {
                logger_->log(LogLevel::error, "ActionExecutor", "Resource-control cleanup failed: " + removed.error().message);
            }
            resource_control_enforced_.store(false, std::memory_order_release);
        }
        logger_->log(LogLevel::info, "ActionExecutor", "Stopped execution loop");
    }
}

void ActionExecutor::execution_loop(std::stop_token stoken) {
    try {
        PolicyDecision decision;
        decision.state = FSMState::NOMINAL;
        decision.shutdown_requested = false;
        while (!stoken.stop_requested() && !halt_requested_.load()) {
            auto start_time = std::chrono::steady_clock::now();
            
            const auto snap = telemetry_->get_latest_snapshot();
            check_sensor_health(snap);
            // Without a trustworthy temperature the policy and arbiter hold
            // their last decision; a missing value must not look like 0 C.
            const bool sensor_ok = snap.has_temperature &&
                                   sensor_monitor_.active_fault() == diagnostics::SensorFault::None;
            if (sensor_ok) {
                wal::TelemetrySnapshot tsnap = {{"temp_cpu", snap.current_temp_c}};
                if (snap.has_power) tsnap["power_total"] = snap.current_power_w;
                decision = policy_engine_->evaluate_tick(tsnap);

                if (!apply_resource_control(snap.current_temp_c, snap.current_power_w)) {
                    daemon_bus_->publish({DaemonEvent::Type::FatalError});
                    break;
                }
            }

            if (decision.shutdown_requested) {
                logger_->log(LogLevel::critical, "ActionExecutor", "Shutdown requested by policy");
                daemon_bus_->publish({DaemonEvent::Type::Shutdown});
                break;
            }

            std::optional<double> rate = decision.target_rate;
            const auto& state = decision.state.val;
            if (state != "NOMINAL" && state != "MODEL_ADAPTED" && state != "LIGHT_MODEL") {
                rate = std::min(rate.value_or(kDegradedMaxRate), kDegradedMaxRate);
            }
            enter_state(state, rate);
            if (snap.sequence != 0 && !sensor_ok) {
                rate = std::min(rate.value_or(kSensorFaultRate), kSensorFaultRate);
            }

            auto active_model_id = inference_manager_->get_active_model_id();
            if (active_model_id != decision.target_model_id && !decision.target_model_id.empty()) {
                auto res = inference_manager_->switch_model(decision.target_model_id);
                if (!res) {
                    logger_->log(LogLevel::error, "ActionExecutor", std::string("Failed to switch model: ") + res.error().what());
                } else {
                    logger_->log(LogLevel::info, "ActionExecutor", "Model adaptation executed: " + active_model_id + " -> " + decision.target_model_id);
                    action_registry_.execute("model_switch", decision.target_model_id);
                    active_model_id = decision.target_model_id;
                }
            }

            // The workload owns names, shape, type, and lifetime of its input
            // tensors. ActionExecutor only orchestrates the selected model.
            auto spec_opt = inference_manager_->get_model_spec(active_model_id);
            if (!spec_opt) {
                logger_->log(LogLevel::critical, "ActionExecutor", "Active model has no input contract: " + active_model_id);
                daemon_bus_->publish({DaemonEvent::Type::FatalError});
                break;
            }
            auto inputs = workload_input_provider_(*spec_opt);
            if (!inputs) {
                logger_->log(LogLevel::critical, "ActionExecutor", std::string("Workload input acquisition failed: ") + inputs.error().what());
                daemon_bus_->publish({DaemonEvent::Type::FatalError});
                break;
            }

            auto infer_start = std::chrono::steady_clock::now();
            auto submitted = inference_manager_->submit_async(std::move(inputs.value()));
            auto infer_res = submitted ? inference_manager_->wait_request(submitted.value(), std::chrono::seconds(30))
                                       : Result<backend::InferenceResult>(submitted.error());
            auto infer_end = std::chrono::steady_clock::now();

            if (!infer_res || infer_res.value().status != backend::InferenceStatus::Completed) {
                const std::string reason = !infer_res ? infer_res.error().what()
                    : "request completed with non-success status " + std::to_string(static_cast<int>(infer_res.value().status));
                logger_->log(LogLevel::error, "ActionExecutor", "Inference failed: " + reason);
            } else {
                double latency_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
                uint64_t count = ++inference_count_;

                InferenceEvent evt;
                evt.timestamp = std::chrono::system_clock::now();
                evt.inference_count = count;
                evt.state = decision.state.val;
                evt.backend = spec_opt->backend;
                evt.model_id = active_model_id;
                evt.latency_ms = latency_ms;
                const double unmeasured = std::numeric_limits<double>::quiet_NaN();
                evt.temp_c = snap.has_temperature ? snap.current_temp_c : unmeasured;
                evt.power_w = snap.has_power ? snap.current_power_w : unmeasured;
                evt.throttled = snap.is_throttled;
                evt.resource_control_enforced = resource_control_enforced();
                evt.resource_control_error = resource_control_ ? resource_control_error()
                                                               : "resource control not configured";

                if (inference_bus_) {
                    inference_bus_->publish(evt);
                }

                auto& obs = arise::observability::ObservabilityManager::instance();
                obs.record_inference(evt.latency_ms);
                obs.update_telemetry(evt.temp_c, evt.power_w, snap.cpu_freq_mhz, snap.is_throttled, evt.resource_control_enforced);

                // Export human-readable CLI status file
                const std::string run_dir = std::getenv("ARISE_RUN_DIR") ? std::getenv("ARISE_RUN_DIR") : "/run/arise";
                static const auto hw_inv = arise::hardware::HardwareDiscoveryManager::discover();
                if (!obs.export_status_json(run_dir, hw_inv, active_model_id, evt.state)) {
                    logger_->log(LogLevel::error, "ActionExecutor", "Unable to write generic status to " + run_dir);
                }

                logger_->log(LogLevel::info, "ActionExecutor",
                    "Inference #" + std::to_string(count) + 
                    " | State: " + evt.state + 
                    " | Model: " + active_model_id + 
                    " | Backend: " + evt.backend +
                    " | Latency: " + std::to_string(latency_ms) + "ms" + 
                    " | Temp: " + (snap.has_temperature ? std::to_string(snap.current_temp_c) + "C" : std::string("n/a")) +
                    " | Power: " + (snap.has_power ? std::to_string(snap.current_power_w) + "W" : std::string("n/a")));
            }

            auto end_time = std::chrono::steady_clock::now();
            auto duration = end_time - start_time;
            
            const double target_rate = rate.value_or(1000.0);
            // A zero rate only accompanies shutdown, handled above.
            const auto frame_budget = std::chrono::milliseconds(
                target_rate > 0 ? static_cast<int>(1000.0 / target_rate) : 1000);
            // Base control frequency is 200ms. The wait ends early on stop.
            const auto wait_time = std::max(std::chrono::milliseconds(200), frame_budget);
            if (duration < wait_time) {
                std::unique_lock lock(wait_mutex_);
                wait_cv_.wait_until(lock, stoken, start_time + wait_time, [this] { return halt_requested_.load(); });
            }
        }
    } catch (const std::exception& e) {
        logger_->log(LogLevel::critical, "ActionExecutor", std::string("Exception in executor loop: ") + e.what());
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
    } catch (...) {
        logger_->log(LogLevel::critical, "ActionExecutor", "Unknown exception in executor loop");
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
    }
}

} // namespace arise
