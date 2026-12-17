#pragma once

#include "arise/backend/backend_interface.hpp"
#ifdef HAS_ONNX
#include <onnxruntime_cxx_api.h>
#else
namespace Ort {
    enum OrtLoggingLevel { ORT_LOGGING_LEVEL_WARNING_STUB = 0 };
    enum OrtAllocatorType { OrtArenaAllocator_STUB = 0 };
    enum OrtMemType { OrtMemTypeDefault_STUB = 0 };
    enum GraphOptimizationLevel { ORT_ENABLE_ALL = 0 };

    struct Env {
        Env(int, const char*) {}
    };
    struct SessionOptions {
        void SetIntraOpNumThreads(int) {}
        void SetGraphOptimizationLevel(GraphOptimizationLevel) {}
    };
    struct Session {
        Session() = default;
    };
    struct MemoryInfo {
        static MemoryInfo CreateCpu(int, int) { return {}; }
    };
}
using Ort::GraphOptimizationLevel;
#ifndef ORT_LOGGING_LEVEL_WARNING
#define ORT_LOGGING_LEVEL_WARNING 0
#endif
#ifndef OrtArenaAllocator
#define OrtArenaAllocator 1
#endif
#ifndef OrtMemTypeDefault
#define OrtMemTypeDefault 0
#endif
#endif
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
#include <memory>

namespace arise {
namespace backend {

class ONNXModelHandle : public IModelHandle {
public:
    ONNXModelHandle(std::string id, Ort::Session session, std::vector<std::string> input_names, std::vector<std::string> output_names)
        : id_(std::move(id)), session_(std::move(session)), input_names_(std::move(input_names)), output_names_(std::move(output_names)) {}

    const std::string& get_id() const override { return id_; }
    Ort::Session& get_session() { return session_; }
    const std::vector<std::string>& get_input_names() const { return input_names_; }
    const std::vector<std::string>& get_output_names() const { return output_names_; }

private:
    std::string id_;
    Ort::Session session_;
    std::vector<std::string> input_names_;
    std::vector<std::string> output_names_;
};

class ONNXEngine : public IBackendEngine {
public:
    ONNXEngine();
    ~ONNXEngine() override;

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

    Ort::SessionOptions session_options_;
    Ort::MemoryInfo memory_info_;

    std::atomic<uint64_t> next_request_id_{1};
    mutable std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::vector<std::shared_ptr<RequestItem>> request_queue_;
    std::unordered_map<uint64_t, std::shared_ptr<RequestItem>> all_requests_;
    // Finished requests stay queryable, but only the most recent ones.
    static constexpr std::size_t kRetainedRequests = 16;
    std::deque<uint64_t> request_history_;

    std::atomic<bool> worker_running_{true};
    std::thread worker_thread_;
};

} // namespace backend
} // namespace arise
