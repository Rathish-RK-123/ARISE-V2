#pragma once

#include "arise/backend/backend_interface.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct whisper_context;

namespace arise {
namespace backend {

struct WhisperContextDeleter {
    void operator()(struct whisper_context* ctx) const;
};

class WhisperModelHandle : public IModelHandle {
public:
    WhisperModelHandle(std::string id, std::string path, struct whisper_context* ctx, 
                       uint64_t generation = 1, size_t max_ctx = 512, int beam_size = 5)
        : id_(std::move(id)), path_(std::move(path)), 
          ctx_(ctx ? std::shared_ptr<struct whisper_context>(ctx, WhisperContextDeleter()) : nullptr),
          generation_(generation), max_ctx_length_(max_ctx), beam_size_(beam_size) {}

    WhisperModelHandle(std::string id, std::string path, std::shared_ptr<struct whisper_context> ctx,
                       uint64_t generation = 1, size_t max_ctx = 512, int beam_size = 5)
        : id_(std::move(id)), path_(std::move(path)), ctx_(std::move(ctx)),
          generation_(generation), max_ctx_length_(max_ctx), beam_size_(beam_size) {}

    ~WhisperModelHandle() override = default;

    const std::string& get_id() const override { return id_; }
    const std::string& get_path() const { return path_; }
    uint64_t get_generation() const { return generation_; }
    
    struct whisper_context* get_ctx() const { return ctx_.get(); }
    std::shared_ptr<struct whisper_context> get_shared_ctx() const { return ctx_; }

private:
    std::string id_;
    std::string path_;
    std::shared_ptr<struct whisper_context> ctx_{nullptr};
    uint64_t generation_{1};
    size_t max_ctx_length_{512};
    int beam_size_{5};
};

struct RequestSnapshot {
    std::shared_ptr<WhisperModelHandle> model_handle;
    uint64_t model_generation{0};
    int beam_size{5};
    int duration_ms{0};
    bool greedy_strategy{false};
    bool emergency_mode{false};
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

    // ASR Runtime Controls
    Result<void> switch_model_safe(const std::string& model_id, const std::string& model_path);
    void set_default_beam_size(int beam_size);
    void set_default_chunk_duration(int duration_ms);
    void set_emergency_mode(bool emergency);

    // Status Authority
    std::string get_active_model_id() const;
    uint64_t get_model_generation() const;
    std::string get_backend_state() const;
    int get_current_beam_size() const;
    int get_current_chunk_duration() const;
    size_t get_process_rss_kb() const;
    size_t get_all_requests_count() const;

private:
    struct RequestItem {
        InferenceRequest request;
        RequestSnapshot snapshot;
        InferenceStatus status{InferenceStatus::Pending};
        InferenceResult result;
        std::condition_variable cv;
        std::atomic<bool> cancelled{false};
    };

    void worker_loop();
    std::string resolve_model_path(const std::string& model_id, const std::string& provided_path) const;

    std::atomic<uint64_t> next_request_id_{1};
    std::atomic<uint64_t> global_model_generation_{1};

    mutable std::mutex model_mutex_;
    std::shared_ptr<WhisperModelHandle> current_model_;

    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<std::shared_ptr<RequestItem>> request_queue_;
    std::unordered_map<uint64_t, std::shared_ptr<RequestItem>> all_requests_;

    std::atomic<int> default_beam_size_{5};
    std::atomic<int> default_chunk_duration_ms_{0};
    std::atomic<bool> emergency_mode_{false};

    std::thread worker_thread_;
    std::atomic<bool> worker_running_{true};
};

} // namespace backend
} // namespace arise
