#pragma once

#include "arise/backend/backend_interface.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace arise {
namespace backend {

class LlamaModelHandle : public IModelHandle {
public:
    LlamaModelHandle(std::string id, void* ctx, int ctx_size, int batch_size)
        : id_(std::move(id)), ctx_(ctx), ctx_size_(ctx_size), batch_size_(batch_size) {}

    const std::string& get_id() const override { return id_; }
    void* get_context() const { return ctx_; }
    int get_ctx_size() const { return ctx_size_; }
    int get_batch_size() const { return batch_size_; }

    void set_ctx_size(int size) { ctx_size_ = size; }
    void set_batch_size(int size) { batch_size_ = size; }

private:
    std::string id_;
    void* ctx_; // Handle to llama_context / model
    int ctx_size_;
    int batch_size_;
};

class LlamaEngine : public IBackendEngine {
public:
    LlamaEngine();
    ~LlamaEngine() override;

    Result<std::unique_ptr<IModelHandle>> load_model(const std::string& model_id, 
                                                     const std::string& model_path) override;

    BackendCapabilities get_capabilities() const override;

    Result<uint64_t> submit(InferenceRequest request) override;
    Result<InferenceStatus> poll(uint64_t request_id) override;
    Result<InferenceResult> wait(uint64_t request_id, 
                                 std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) override;
    Result<void> cancel(uint64_t request_id) override;
    Result<InferenceResult> get_result(uint64_t request_id) override;

    Result<void> infer(IModelHandle* active_handle, 
                       std::span<const Tensor> inputs, 
                       std::span<Tensor> outputs) override;

private:
    void worker_loop();

    struct RequestItem {
        InferenceRequest request;
        InferenceStatus status{InferenceStatus::Pending};
        InferenceResult result;
        bool cancelled{false};
        std::condition_variable cv;
    };

    std::atomic<uint64_t> next_request_id_{1};
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<std::shared_ptr<RequestItem>> request_queue_;
    std::unordered_map<uint64_t, std::shared_ptr<RequestItem>> all_requests_;

    std::atomic<bool> worker_running_{true};
    std::thread worker_thread_;
};

} // namespace backend
} // namespace arise
