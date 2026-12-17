#pragma once

#include "arise/backend/backend_interface.hpp"
#include "arise/contract.hpp"
#include "arise/phase1.hpp"

#include <memory>
#include <unordered_map>
#include <string>
#include <mutex>
#include <span>
#include <atomic>

namespace arise {
namespace backend {

class InferenceManager {
public:
    InferenceManager(std::shared_ptr<IBackendEngine> engine, 
                     std::shared_ptr<Logger> logger);

    // Pre-load all models specified in the QoS contract to guarantee fast context switching
    Result<void> initialize(const QoSContract& contract);

    // Destroys model handles, then the backend. Used before a backend restart.
    void unload();
    // Installs a fresh backend after unload() and preloads the models again.
    Result<void> reload(std::shared_ptr<IBackendEngine> engine, const QoSContract& contract);
    // False while the backend is still working on the request.
    [[nodiscard]] bool request_finished(uint64_t request_id);

    // O(1) context switch to another loaded model. Should take < 10us.
    Result<void> switch_model(const std::string& model_id);

    // Submit asynchronous inference request on active model
    Result<uint64_t> submit_async(std::vector<Tensor> inputs, 
                                  int priority = 0, 
                                  StreamCallback stream_callback = nullptr);

    // Run synchronous inference on the currently active model
    Result<void> infer(std::span<const Tensor> inputs, std::span<Tensor> outputs);

    // Wait for an async inference request to complete
    Result<InferenceResult> wait_request(uint64_t request_id, 
                                         std::chrono::milliseconds timeout = std::chrono::milliseconds::max());

    // Get model specification for a preloaded model
    std::optional<ModelSpec> get_model_spec(const std::string& model_id) const;

    // Get the currently active model ID
    std::string get_active_model_id() const;

    // Get underlying backend engine
    std::shared_ptr<IBackendEngine> get_engine() const { return engine_; }

private:
    std::shared_ptr<IBackendEngine> engine_;
    std::shared_ptr<Logger> logger_;

    std::unordered_map<std::string, std::unique_ptr<IModelHandle>> preloaded_models_;
    std::unordered_map<std::string, ModelSpec> model_specs_;
    
    // Fast pointer for O(1) context switching
    IModelHandle* active_model_{nullptr};
    std::atomic<IModelHandle*> active_model_atomic_{nullptr};
    mutable std::mutex switch_mutex_;
};

} // namespace backend
} // namespace arise
