#include "arise/backend/inference_manager.hpp"

namespace arise {
namespace backend {

InferenceManager::InferenceManager(std::shared_ptr<IBackendEngine> engine, 
                                   std::shared_ptr<Logger> logger)
    : engine_(std::move(engine)), logger_(std::move(logger)) {}

Result<void> InferenceManager::initialize(const QoSContract& contract) {
    std::lock_guard<std::mutex> lock(switch_mutex_);
    
    if (!engine_) {
        return Error(ErrorCode::invalid_argument, "No backend engine provided");
    }

    if (contract.models.empty()) {
        return Error(ErrorCode::parse_failure, "No models specified in contract");
    }

    logger_->log(LogLevel::info, "InferenceManager", "Preloading " + std::to_string(contract.models.size()) + " models");

    preloaded_models_.clear();
    model_specs_.clear();

    for (const auto& model_spec : contract.models) {
        auto res = engine_->load_model(model_spec.id, model_spec.path);
        if (!res) {
            return Error(ErrorCode::io_failure, "Failed to load model " + model_spec.id + ": " + res.error().what());
        }
        
        preloaded_models_[model_spec.id] = std::move(res.value());
        model_specs_[model_spec.id] = model_spec;
        logger_->log(LogLevel::info, "InferenceManager", "Successfully preloaded model: " + model_spec.id);
    }

    // Set the initial active model to the first one in the contract
    active_model_ = preloaded_models_[contract.models.front().id].get();
    active_model_atomic_.store(active_model_, std::memory_order_release);
    
    return {};
}

void InferenceManager::unload() {
    std::lock_guard<std::mutex> lock(switch_mutex_);
    active_model_atomic_.store(nullptr, std::memory_order_release);
    active_model_ = nullptr;
    preloaded_models_.clear();
    engine_.reset();
}

Result<void> InferenceManager::reload(std::shared_ptr<IBackendEngine> engine, const QoSContract& contract) {
    unload();
    {
        std::lock_guard<std::mutex> lock(switch_mutex_);
        engine_ = std::move(engine);
    }
    return initialize(contract);
}

bool InferenceManager::request_finished(uint64_t request_id) {
    if (!engine_) return true;
    const auto status = engine_->poll(request_id);
    return !status || (status.value() != InferenceStatus::Pending && status.value() != InferenceStatus::Running &&
                       status.value() != InferenceStatus::Cancelling);
}

Result<void> InferenceManager::switch_model(const std::string& model_id) {
    std::lock_guard<std::mutex> lock(switch_mutex_);
    
    auto it = preloaded_models_.find(model_id);
    if (it == preloaded_models_.end()) {
        return Error(ErrorCode::not_found, "Model ID not preloaded: " + model_id);
    }

    active_model_ = it->second.get();
    active_model_atomic_.store(active_model_, std::memory_order_release);
    logger_->log(LogLevel::trace, "InferenceManager", "Context switched to model: " + model_id);
    return {};
}

Result<uint64_t> InferenceManager::submit_async(std::vector<Tensor> inputs, 
                                               int priority, 
                                               StreamCallback stream_callback) {
    IModelHandle* handle = active_model_atomic_.load(std::memory_order_acquire);
    if (!handle) {
        return Error(ErrorCode::invalid_argument, "No active model handle for async inference");
    }

    InferenceRequest req;
    req.model_handle = handle;
    req.model_id = handle->get_id();
    req.inputs = std::move(inputs);
    req.priority = priority;
    req.stream_callback = std::move(stream_callback);

    return engine_->submit(std::move(req));
}

Result<InferenceResult> InferenceManager::wait_request(uint64_t request_id, 
                                                      std::chrono::milliseconds timeout) {
    if (!engine_) {
        return Error(ErrorCode::invalid_argument, "No backend engine available");
    }
    return engine_->wait(request_id, timeout);
}

Result<void> InferenceManager::infer(std::span<const Tensor> inputs, std::span<Tensor> outputs) {
    // Lock-free read on fast path
    IModelHandle* handle = active_model_atomic_.load(std::memory_order_acquire);
    
    if (!handle) {
        return Error(ErrorCode::invalid_argument, "No active model handle for inference");
    }

    return engine_->infer(handle, inputs, outputs);
}

std::string InferenceManager::get_active_model_id() const {
    IModelHandle* handle = active_model_atomic_.load(std::memory_order_acquire);
    if (handle) {
        return handle->get_id();
    }
    return "";
}

std::optional<ModelSpec> InferenceManager::get_model_spec(const std::string& model_id) const {
    std::lock_guard<std::mutex> lock(switch_mutex_);
    auto it = model_specs_.find(model_id);
    if (it != model_specs_.end()) {
        return it->second;
    }
    return std::nullopt;
}

} // namespace backend
} // namespace arise
