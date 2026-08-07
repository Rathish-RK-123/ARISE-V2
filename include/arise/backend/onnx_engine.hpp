#pragma once

#include "arise/backend/backend_interface.hpp"
#include <onnxruntime_cxx_api.h>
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

    Ort::Env env_;
    Ort::SessionOptions session_options_;
    Ort::MemoryInfo memory_info_;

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
