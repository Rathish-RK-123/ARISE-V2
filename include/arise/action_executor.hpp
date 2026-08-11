#pragma once
#include "arise/phase1.hpp"
#include "arise/daemon.hpp"
#include "arise/policy_engine.hpp"
#include "arise/backend/inference_manager.hpp"
#include "arise/telemetry.hpp"
// Removed camera_pipeline.hpp include
class CameraPipeline;
#include <thread>
#include <atomic>
#include <memory>
#include <chrono>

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
                   std::shared_ptr<wal::WorkloadPlugin> plugin = nullptr);
    ~ActionExecutor();

    void start();
    void stop();

    uint64_t get_inference_count() const { return inference_count_.load(std::memory_order_relaxed); }

private:
    void execution_loop(std::stop_token stoken);

    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;
    std::shared_ptr<EventBus<InferenceEvent>> inference_bus_;
    std::shared_ptr<Logger> logger_;
    std::shared_ptr<PolicyEngine> policy_engine_;
    std::shared_ptr<backend::InferenceManager> inference_manager_;
    std::shared_ptr<TelemetryEngine> telemetry_;
    std::shared_ptr<CameraPipeline> camera_;
    std::shared_ptr<wal::WorkloadPlugin> plugin_;
    wal::ActionRegistry action_registry_;

    std::jthread executor_thread_;
    std::atomic<bool> running_{false};
    std::atomic<uint64_t> inference_count_{0};
    EventBus<DaemonEvent>::Subscription stop_sub_;
};

} // namespace arise
