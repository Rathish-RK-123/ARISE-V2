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

    // O(1) context switch to another loaded model. Should take < 10us.
    Result<void> switch_model(const std::string& model_id);

    // Run inference on the currently active model
    Result<void> infer(std::span<const Tensor> inputs, std::span<Tensor> outputs);

    // Get the currently active model ID
    std::string get_active_model_id() const;

private:
    std::shared_ptr<IBackendEngine> engine_;
    std::shared_ptr<Logger> logger_;

    std::unordered_map<std::string, std::unique_ptr<IModelHandle>> preloaded_models_;
    
    // Fast pointer for O(1) context switching
    IModelHandle* active_model_{nullptr};
    std::atomic<IModelHandle*> active_model_atomic_{nullptr};
    mutable std::mutex switch_mutex_;
};

} // namespace backend
} // namespace arise
