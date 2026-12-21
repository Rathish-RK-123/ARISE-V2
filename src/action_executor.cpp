#include "arise/action_executor.hpp"
#include "arise/core/process_stats.hpp"
#include "arise/wal/workload_plugin.hpp"
#include "arise/hardware/accelerator_inventory.hpp"
#include "arise/observability.hpp"
#include <algorithm>
#include <ctime>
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

std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch()).count();
}

diagnostics::FaultCode classify_inference_error(const std::string& message) {
    if (message.find("worker timed out") != std::string::npos) return diagnostics::FaultCode::InferenceTimeout;
    if (message.find("plugin worker") != std::string::npos) return diagnostics::FaultCode::BackendFailure;
    for (const char* marker : {"bad_alloc", "bad allocation", "Failed to allocate", "out of memory"}) {
        if (message.find(marker) != std::string::npos) return diagnostics::FaultCode::AllocationFailure;
    }
    return diagnostics::FaultCode::InferenceFailure;
}

// CPU used by the daemon plus its plugin worker, if any.
double workload_cpu_seconds(const pid_t worker) {
    timespec time{};
    ::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &time);
    double seconds = static_cast<double>(time.tv_sec) + static_cast<double>(time.tv_nsec) * 1e-9;
    if (worker > 0) {
        if (const auto ticks = process_cpu_ticks("/", std::to_string(worker))) {
            seconds += static_cast<double>(*ticks) / static_cast<double>(::sysconf(_SC_CLK_TCK));
        }
    }
    return seconds;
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

bool ActionExecutor::start() {
    if (running_.exchange(true)) return true;
    if (!workload_input_provider_) {
        running_.store(false, std::memory_order_release);
        logger_->log(LogLevel::critical, "ActionExecutor", "No workload-owned input provider is configured");
        daemon_bus_->publish({DaemonEvent::Type::FatalError});
        return false;
    }
    if (!initialize_resource_control()) {
        running_.store(false, std::memory_order_release);
        if (faults_) {
            faults_->signal(diagnostics::Signal::ActivationResourceError, resource_control_error());
            faults_->raise(diagnostics::FaultCode::ResourceControlFailure, workload_, "resource arbiter",
                           resource_control_error());
        } else {
            daemon_bus_->publish({DaemonEvent::Type::FatalError});
        }
        return false;
    }
    halt_requested_.store(false);
    // Plugin instances outlive the executor; clear any earlier degradation.
    if (plugin_) plugin_->execute_action("RESTORE_NOMINAL", 0.0F);
    logger_->log(LogLevel::info, "ActionExecutor", "Starting execution loop");
    publish_health();
    if (faults_) {
        stall_watchdog_ = std::jthread([this](std::stop_token token) { watch_for_stall(std::move(token)); });
    }
    if (predictive_) predictive_->start();
    executor_thread_ = std::jthread(&ActionExecutor::execution_loop, this);
    return true;
}

std::string ActionExecutor::resource_control_error() const {
    std::lock_guard lock(resource_control_mutex_);
    return resource_control_error_;
}

bool ActionExecutor::initialize_resource_control() {
    if (!resource_control_) return true;
    auto tenant = resource_control_->tenant;
    const auto id = tenant.id;
    const bool isolated = plugin_ && plugin_->isolated();
    if (isolated) {
        // Only the plugin's own process is the workload. The daemon (control loop,
        // safety layer, recovery) stays outside the quota, so a busy workload
        // cannot starve the code that is meant to protect it.
        if (const pid_t worker = plugin_->worker_pid(); worker > 0) tenant.pid = static_cast<int>(worker);
        else tenant.pid.reset();
    } else {
        tenant.pid = static_cast<int>(::getpid());
    }
    auto registered = resource_control_->arbiter->register_tenant(std::move(tenant));
    if (registered && isolated) {
        // A worker that is restarted later is born outside the limits: place it before it is used.
        auto* arbiter = resource_control_->arbiter.get();
        plugin_->set_worker_spawn_hook([arbiter, id](const pid_t child) {
            return static_cast<bool>(arbiter->attach_process(id, static_cast<int>(child)));
        });
    }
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
    if (faults_) {
        using diagnostics::FaultCode;
        if (state == "NOMINAL") {
            faults_->set_resolution(FaultCode::ThermalLimit, workload_, diagnostics::Resolution::Resolved);
        } else {
            faults_->signal(diagnostics::Signal::ThermalAdaptation, state);
            faults_->raise(FaultCode::ThermalLimit, workload_, "policy engine", "state " + state);
        }
    }
}

void ActionExecutor::enable_recovery(const RecoverySpec& spec, std::shared_ptr<diagnostics::FaultManager> faults,
                                     std::string workload, RecoveryHooks hooks) {
    faults_ = std::move(faults);
    workload_ = std::move(workload);
    hooks_ = std::move(hooks);
    inference_timeout_ = std::chrono::milliseconds(spec.inference_timeout_ms);
    recovery_ = std::make_unique<diagnostics::RecoveryManager>(
        spec, *faults_, workload_,
        diagnostics::RecoveryManager::Capabilities{static_cast<bool>(hooks_.restart_backend),
                                                   static_cast<bool>(hooks_.restart_workload)},
        hooks_.health);
}

void ActionExecutor::run_recovery_action(const diagnostics::RecoveryAction action) {
    using diagnostics::RecoveryAction;
    if (action == RecoveryAction::Adapt) {
        // The lower rate comes from RecoveryManager::rate_limit_hz().
        recovery_->action_completed(true, "rate limited to 1 Hz");
        return;
    }
    // Tearing down a backend that is still executing would block forever.
    if (unfinished_request_ && !inference_manager_->request_finished(*unfinished_request_)) {
        recovery_->action_completed(false, "a request is still executing and cannot be cancelled");
        return;
    }
    unfinished_request_.reset();
    const auto& hook = action == RecoveryAction::RestartBackend ? hooks_.restart_backend : hooks_.restart_workload;
    try {
        const auto result = hook ? hook() : Result<void>(Error(ErrorCode::invalid_argument, "not supported"));
        if (result) {
            // A new backend has no memory of earlier adaptation: send it again.
            adaptation_state_ = "NOMINAL";
            recovery_->action_completed(true, "");
        } else {
            recovery_->action_completed(false, result.error().what());
        }
    } catch (const std::exception& e) {
        recovery_->action_completed(false, e.what());
    }
}

void ActionExecutor::publish_health() {
    using arise::observability::DaemonHealthState;
    const bool degraded = (recovery_ && (recovery_->recovering() || recovery_->unavailable())) ||
                          adaptation_state_ != "NOMINAL" ||
                          sensor_monitor_.active_fault() != diagnostics::SensorFault::None;
    arise::observability::ObservabilityManager::instance().set_health_state(
        degraded ? DaemonHealthState::Degraded : DaemonHealthState::Healthy);
}

void ActionExecutor::wait_until(std::stop_token& stoken, const std::chrono::steady_clock::time_point until) {
    std::unique_lock lock(wait_mutex_);
    wait_cv_.wait_until(lock, stoken, until, [this] { return halt_requested_.load(); });
}

// A synchronous backend that hangs cannot be interrupted from inside the
// process. Say so, once, instead of looking healthy.
void ActionExecutor::watch_for_stall(std::stop_token stoken) {
    std::int64_t reported = 0;
    while (!stoken.stop_requested()) {
        const auto since = inflight_since_ms_.load();
        if (since != 0 && since != reported && steady_ms() - since > inference_timeout_.count()) {
            reported = since;
            faults_->raise(diagnostics::FaultCode::ExecutionStalled, workload_, "inference backend",
                           "no result after " + std::to_string(inference_timeout_.count()) + " ms");
            arise::observability::ObservabilityManager::instance().set_health_state(
                arise::observability::DaemonHealthState::Error);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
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
    if (!diagnostics::append_record(diagnostics::default_history_path(), *record, response)) {
        logger_->log(LogLevel::error, "Diagnostics", "Unable to write diagnostic record to " + diagnostics::default_history_path().string());
    }
    if (faults_) {
        using diagnostics::FaultCode;
        if (record->raised) {
            faults_->signal(diagnostics::Signal::SensorFault, response);
            faults_->raise(FaultCode::ThermalSensor, workload_, "thermal sensor",
                           diagnostics::to_string(record->fault));
        } else {
            faults_->set_resolution(FaultCode::ThermalSensor, workload_, diagnostics::Resolution::Resolved);
        }
    }
}

void ActionExecutor::stop() {
    if (running_.exchange(false)) {
        if (executor_thread_.joinable()) {
            executor_thread_.request_stop();
            wait_cv_.notify_all();
            executor_thread_.join();
        }
        if (stall_watchdog_.joinable()) {
            stall_watchdog_.request_stop();
            stall_watchdog_.join();
        }
        if (predictive_) predictive_->stop();
        if (resource_control_) {
            const auto tenant_id = resource_control_->tenant.id;
            const bool isolated = plugin_ && plugin_->isolated();
            if (isolated) plugin_->set_worker_spawn_hook(nullptr);
            // The cgroup cannot be removed while the worker is still in it.
            if (const pid_t worker = isolated ? plugin_->worker_pid() : -1; worker > 0) {
                (void)resource_control_->arbiter->detach_process(tenant_id, static_cast<int>(worker));
            }
            if (!isolated) {
                if (const auto detached = resource_control_->arbiter->detach_process(tenant_id, static_cast<int>(::getpid())); !detached) {
                    logger_->log(LogLevel::error, "ActionExecutor", "Resource-control detach failed: " + detached.error().message);
                }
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
                    if (!recovery_) {
                        daemon_bus_->publish({DaemonEvent::Type::FatalError});
                        break;
                    }
                    // Required limits are gone: stop rather than run unbounded.
                    recovery_->report_failure(diagnostics::FaultCode::ResourceControlFailure, "resource arbiter",
                                              resource_control_error());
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

            if (recovery_) {
                if (start_time - last_pressure_sample_ >= std::chrono::seconds(1)) {
                    last_pressure_sample_ = start_time;
                    pressure_.sample(*faults_, workload_);
                    if (state != "NOMINAL") faults_->signal(diagnostics::Signal::ThermalAdaptation, state);
                    // Three unhealthy probes in a row, even if inferences "succeed".
                    const auto unhealthy = hooks_.health && !recovery_->recovering() ? hooks_.health() : std::nullopt;
                    unhealthy_probes_ = unhealthy ? unhealthy_probes_ + 1 : 0;
                    if (unhealthy_probes_ >= 3) {
                        unhealthy_probes_ = 0;
                        recovery_->report_failure(diagnostics::FaultCode::PluginHealth, "health probe", *unhealthy, true);
                    }
                }
                recovery_->set_thermal_critical(state == "EMERGENCY" || state == "SHUTDOWN");
                const auto directive = recovery_->next();
                using Kind = diagnostics::Directive::Kind;
                if (directive.kind == Kind::Unavailable) {
                    publish_health();
                    if (unfinished_request_ && !inference_manager_->request_finished(*unfinished_request_)) {
                        // Releasing would hang on the stuck request. Stay idle
                        // and responsive; an operator has to restart the daemon.
                        wait_until(stoken, start_time + std::chrono::milliseconds(200));
                        continue;
                    }
                    daemon_bus_->publish({DaemonEvent::Type::WorkloadUnavailable});
                    break;
                }
                if (directive.kind == Kind::Execute) run_recovery_action(directive.action);
                if (directive.kind != Kind::Run) {
                    publish_health();
                    wait_until(stoken, start_time + std::chrono::milliseconds(200));
                    continue;
                }
                if (const auto limit = recovery_->rate_limit_hz()) {
                    rate = std::min(rate.value_or(*limit), *limit);
                }
            }

            // Forecast-driven slowdown sits below safety and recovery limits:
            // it can only lower the rate further.
            if (predictive_) {
                predictive_->set_temperature(sensor_ok ? std::optional<double>(snap.current_temp_c) : std::nullopt);
                predictive_->set_recovering(recovery_ && recovery_->recovering());
                if (const auto limit = predictive_->rate_limit_hz()) {
                    rate = std::min(rate.value_or(*limit), *limit);
                }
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
            using diagnostics::FaultCode;
            const auto failed = [this](const FaultCode code, const char* subsystem, const std::string& reason) {
                arise::observability::ObservabilityManager::instance().record_error();
                recovery_->report_failure(code, subsystem, reason);
                publish_health();
            };
            auto spec_opt = inference_manager_->get_model_spec(active_model_id);
            if (!spec_opt) {
                logger_->log(LogLevel::critical, "ActionExecutor", "Active model has no input contract: " + active_model_id);
                if (!recovery_) {
                    daemon_bus_->publish({DaemonEvent::Type::FatalError});
                    break;
                }
                failed(FaultCode::BackendFailure, "inference manager", "no usable model");
                wait_until(stoken, start_time + std::chrono::milliseconds(200));
                continue;
            }

            auto infer_start = std::chrono::steady_clock::now();
            std::optional<Result<backend::InferenceResult>> outcome;
            FaultCode thrown = FaultCode::Unknown;
            std::string thrown_reason;
            std::optional<std::uint64_t> request_id;
            const pid_t worker = plugin_ ? plugin_->worker_pid() : -1;
            const double cpu_before = workload_cpu_seconds(worker);
            try {
                auto inputs = workload_input_provider_(*spec_opt);
                if (!inputs) {
                    logger_->log(LogLevel::critical, "ActionExecutor", std::string("Workload input acquisition failed: ") + inputs.error().what());
                    if (!recovery_) {
                        daemon_bus_->publish({DaemonEvent::Type::FatalError});
                        break;
                    }
                    failed(FaultCode::InputUnavailable, "workload input", inputs.error().what());
                    wait_until(stoken, start_time + std::chrono::seconds(1));
                    continue;
                }
                infer_start = std::chrono::steady_clock::now();
                inflight_since_ms_.store(steady_ms());
                auto submitted = inference_manager_->submit_async(std::move(inputs.value()));
                if (submitted) request_id = submitted.value();
                outcome = submitted ? inference_manager_->wait_request(submitted.value(), inference_timeout_)
                                    : Result<backend::InferenceResult>(submitted.error());
                if (!submitted) thrown = FaultCode::BackendFailure;
            } catch (const std::bad_alloc& e) {
                if (!recovery_) throw;
                thrown = FaultCode::AllocationFailure;
                thrown_reason = e.what();
            } catch (const std::exception& e) {
                if (!recovery_) throw;
                thrown = FaultCode::PluginExecution;
                thrown_reason = e.what();
            }
            inflight_since_ms_.store(0);
            auto infer_end = std::chrono::steady_clock::now();

            if (!outcome) {
                failed(thrown, "inference", thrown_reason);
            } else if (auto& infer_res = *outcome;
                       !infer_res || infer_res.value().status != backend::InferenceStatus::Completed) {
                std::string reason = !infer_res ? infer_res.error().what()
                    : "request completed with non-success status " + std::to_string(static_cast<int>(infer_res.value().status));
                if (infer_res && infer_res.value().error) reason += std::string(": ") + infer_res.value().error->what();
                logger_->log(LogLevel::error, "ActionExecutor", "Inference failed: " + reason);
                if (recovery_) {
                    auto code = thrown != FaultCode::Unknown ? thrown : classify_inference_error(reason);
                    if (infer_res && infer_res.value().status == backend::InferenceStatus::Timeout) {
                        code = FaultCode::InferenceTimeout;
                        unfinished_request_ = request_id;
                    }
                    failed(code, "inference backend", reason);
                }
            } else {
                double latency_ms = std::chrono::duration<double, std::milli>(infer_end - infer_start).count();
                uint64_t count = ++inference_count_;
                if (predictive_) {
                    predictive_->observe_inference(predictive::PredictiveManager::now_s(), latency_ms,
                                                   workload_cpu_seconds(worker) - cpu_before);
                }
                if (recovery_) {
                    // A synchronous backend can only be found slow afterwards.
                    if (infer_end - infer_start > inference_timeout_) {
                        recovery_->report_failure(FaultCode::InferenceTimeout, "inference backend",
                                                  "took " + std::to_string(latency_ms) + " ms");
                    } else {
                        recovery_->report_success();
                    }
                }
                publish_health();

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
            if (duration < wait_time) wait_until(stoken, start_time + wait_time);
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
