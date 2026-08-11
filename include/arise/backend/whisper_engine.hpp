#pragma once

#include "arise/backend/backend_interface.hpp"
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <queue>
#include <thread>
#include <unordered_map>
#include <vector>

namespace arise {
namespace backend {

class WhisperModelHandle : public IModelHandle {
public:
    WhisperModelHandle(std::string id, std::string path, int n_ctx = 512, int beam_size = 5)
        : id_(std::move(id)), path_(std::move(path)), n_ctx_(n_ctx), beam_size_(beam_size) {}

    const std::string& get_id() const override { return id_; }
    const std::string& get_path() const { return path_; }
    int get_n_ctx() const { return n_ctx_; }
    int get_beam_size() const { return beam_size_; }

private:
    std::string id_;
    std::string path_;
    int n_ctx_;
    int beam_size_;
};

class WhisperEngine : public IBackendEngine {
public:
    WhisperEngine();
    ~WhisperEngine() override;

    BackendCapabilities get_capabilities() const override;

    Result<std::unique_ptr<IModelHandle>> load_model(const std::string& model_id, 
                                                             const std::string& model_path) override;

    Result<uint64_t> submit(InferenceRequest request) override;

    Result<InferenceStatus> poll(uint64_t request_id) override;

    Result<InferenceResult> wait(uint64_t request_id, 
                                          std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) override;

    Result<void> cancel(uint64_t request_id) override;

    Result<InferenceResult> get_result(uint64_t request_id) override;

private:
    struct RequestItem {
        InferenceRequest request;
        InferenceStatus status{InferenceStatus::Pending};
        InferenceResult result;
        std::condition_variable cv;
        bool cancelled{false};
    };

    void worker_loop();

    std::atomic<uint64_t> next_request_id_{1};
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<std::shared_ptr<RequestItem>> request_queue_;
    std::unordered_map<uint64_t, std::shared_ptr<RequestItem>> all_requests_;

    std::thread worker_thread_;
    std::atomic<bool> worker_running_{true};
};

} // namespace backend
} // namespace arise
