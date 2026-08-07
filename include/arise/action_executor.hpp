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

namespace arise {

struct InferenceEvent {
    std::chrono::system_clock::time_point timestamp;
    std::string model_id;
    double latency_ms;
    double temp_c;
    bool throttled;
};

class ActionExecutor {
public:
    ActionExecutor(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                   std::shared_ptr<EventBus<InferenceEvent>> inference_bus,
                   std::shared_ptr<Logger> logger,
                   std::shared_ptr<PolicyEngine> policy_engine,
                   std::shared_ptr<backend::InferenceManager> inference_manager,
                   std::shared_ptr<TelemetryEngine> telemetry,
                   std::shared_ptr<CameraPipeline> camera);
    ~ActionExecutor();

    void start();
    void stop();

private:
    void execution_loop(std::stop_token stoken);

    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;
    std::shared_ptr<EventBus<InferenceEvent>> inference_bus_;
    std::shared_ptr<Logger> logger_;
    std::shared_ptr<PolicyEngine> policy_engine_;
    std::shared_ptr<backend::InferenceManager> inference_manager_;
    std::shared_ptr<TelemetryEngine> telemetry_;
    std::shared_ptr<CameraPipeline> camera_;

    std::jthread executor_thread_;
    std::atomic<bool> running_{false};
    EventBus<DaemonEvent>::Subscription stop_sub_;
};

} // namespace arise
