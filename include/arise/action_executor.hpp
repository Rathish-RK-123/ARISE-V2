#pragma once
#include "arise/phase1.hpp"
#include "arise/daemon.hpp"
#include "arise/policy_engine.hpp"
#include "arise/backend/inference_manager.hpp"
#include "arise/backend/workload_input.hpp"
#include "arise/telemetry.hpp"
#include "arise/arbiter/resource_arbiter.hpp"
#include "arise/diagnostics/thermal_sensor_monitor.hpp"
#include "arise/diagnostics/recovery_manager.hpp"
#include "arise/predictive/predictive_manager.hpp"
// Removed camera_pipeline.hpp include
class CameraPipeline;
#include <thread>
#include <atomic>
#include <memory>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <optional>

#include "arise/wal/workload_plugin.hpp"

namespace arise {

struct InferenceEvent {
    std::chrono::system_clock::time_point timestamp;
    uint64_t inference_count{0};
    std::string state;
    std::string backend{"ONNX"};
    std::string model_id;
    double latency_ms{0.0};
    double temp_c{0.0};
    double power_w{0.0};
    bool throttled{false};
    bool resource_control_enforced{false};
    std::string resource_control_error;
};

// Resource control is opt-in because a contract does not implicitly grant the
// daemon cgroup authority. Once supplied, a failure is a runtime failure, not
// a simulation or fallback.
struct ResourceControlBinding {
    std::shared_ptr<arbiter::ResourceArbiter> arbiter;
    arbiter::WorkloadTenant tenant;
};

class ActionExecutor {
public:
    ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                   std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                   std::shared_ptr<Logger> logger,
                   std::shared_ptr<PolicyEngine> policy_engine,
                   std::shared_ptr<backend::InferenceManager> inference_manager,
                   std::shared_ptr<TelemetryEngine> telemetry,
                   std::shared_ptr<CameraPipeline> camera,
                   std::shared_ptr<wal::WorkloadPlugin> plugin = nullptr,
                   backend::WorkloadInputProvider workload_input_provider = nullptr,
                   std::optional<ResourceControlBinding> resource_control = std::nullopt);
    // Source-compatible overload for callers compiled against the Phase 3
    // resource-control constructor. Such callers fail explicitly at start
    // until they supply a workload-owned provider through the primary API.
    ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                   std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                   std::shared_ptr<Logger> logger,
                   std::shared_ptr<PolicyEngine> policy_engine,
                   std::shared_ptr<backend::InferenceManager> inference_manager,
                   std::shared_ptr<TelemetryEngine> telemetry,
                   std::shared_ptr<CameraPipeline> camera,
                   std::shared_ptr<wal::WorkloadPlugin> plugin,
                   std::optional<ResourceControlBinding> resource_control);
    ~ActionExecutor();

    // Mechanisms recovery may use. They reuse the daemon's own lifecycle and
    // inference paths; an empty hook means the capability does not exist.
    struct RecoveryHooks {
        std::function<Result<void>()> restart_backend;
        std::function<Result<void>()> restart_workload;
        diagnostics::RecoveryVerifier::Probe health;
    };
    // Call before start(). Without it, input and resource errors stay fatal.
    void enable_recovery(const RecoverySpec& spec, std::shared_ptr<diagnostics::FaultManager> faults,
                         std::string workload, RecoveryHooks hooks);

    // Call before start(). Forecasts for this workload may then lower its rate.
    void enable_prediction(std::shared_ptr<predictive::PredictiveManager> predictive) {
        predictive_ = std::move(predictive);
    }

    bool start();
    void stop();

    uint64_t get_inference_count() const { return inference_count_.load(std::memory_order_relaxed); }
    [[nodiscard]] bool resource_control_enforced() const { return resource_control_enforced_.load(std::memory_order_acquire); }
    [[nodiscard]] std::string resource_control_error() const;

private:
    void execution_loop(std::stop_token stoken);
    bool initialize_resource_control();
    bool apply_resource_control(double temperature_c, double power_w);
    // Safe to call from any thread, including the executor thread itself.
    void request_halt();
    void enter_state(const std::string& state, std::optional<double> target_rate);
    void check_sensor_health(const TelemetrySnapshot& snap);
    void run_recovery_action(diagnostics::RecoveryAction action);
    void publish_health();
    void wait_until(std::stop_token& stoken, std::chrono::steady_clock::time_point until);
    void watch_for_stall(std::stop_token stoken);

    std::shared_ptr<diagnostics::FaultManager> faults_;
    std::unique_ptr<diagnostics::RecoveryManager> recovery_;
    RecoveryHooks hooks_;
    diagnostics::PressureMonitor pressure_;
    std::shared_ptr<predictive::PredictiveManager> predictive_;
    std::string workload_;
    std::chrono::milliseconds inference_timeout_{30000};
    std::optional<std::uint64_t> unfinished_request_;
    int unhealthy_probes_{0};
    std::atomic<std::int64_t> inflight_since_ms_{0};
    std::chrono::steady_clock::time_point last_pressure_sample_{};
    std::jthread stall_watchdog_;

    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;
    std::shared_ptr<EventBus<InferenceEvent>> inference_bus_;
    std::shared_ptr<Logger> logger_;
    std::shared_ptr<PolicyEngine> policy_engine_;
    std::shared_ptr<backend::InferenceManager> inference_manager_;
    std::shared_ptr<TelemetryEngine> telemetry_;
    std::shared_ptr<CameraPipeline> camera_;
    std::shared_ptr<wal::WorkloadPlugin> plugin_;
    backend::WorkloadInputProvider workload_input_provider_;
    wal::ActionRegistry action_registry_;
    std::optional<ResourceControlBinding> resource_control_;
    mutable std::mutex resource_control_mutex_;
    std::string resource_control_error_;

    diagnostics::ThermalSensorMonitor sensor_monitor_;
    std::uint64_t last_sample_{0};
    std::string adaptation_state_{"NOMINAL"};
    std::atomic<bool> halt_requested_{false};
    std::mutex wait_mutex_;
    std::condition_variable_any wait_cv_;

    std::jthread executor_thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> inference_count_{0};
    std::atomic<bool> resource_control_enforced_{false};
    EventBus<DaemonEvent>::Subscription stop_sub_;
};

} // namespace arise
