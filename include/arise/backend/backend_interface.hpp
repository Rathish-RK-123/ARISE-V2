#pragma once

#include "arise/backend/tensor.hpp"
#include "arise/core/error.hpp"
#include "arise/core/result.hpp"

#include <chrono>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace arise {
namespace backend {

// Status of an asynchronous inference request
enum class InferenceStatus {
    Pending,
    Running,
    Completed,
    Failed,
    Cancelled,
    Timeout,
    Cancelling
};

// Declarative capability discovery for backend engines
struct BackendCapabilities {
    bool supports_async{true};
    bool supports_streaming{false};
    bool supports_batching{false};
    bool supports_quantization{false};
    std::vector<std::string> supported_tensor_formats;
    std::vector<DataType> supported_precisions;
    std::vector<std::string> supported_devices;
};

// Abstract handle for a loaded model/interpreter
class IModelHandle {
public:
    virtual ~IModelHandle() = default;
    virtual const std::string& get_id() const = 0;
};

// Streaming partial chunk for continuous generation models (LLM tokens, Speech audio, Video)
struct InferenceResultPartial {
    uint64_t request_id{0};
    size_t step_index{0};
    std::string text_chunk;
    std::vector<Tensor> tensors;
    bool is_final{false};
};

using StreamCallback = std::function<void(const InferenceResultPartial&)>;

// Encapsulates a complete inference request
struct InferenceRequest {
    uint64_t request_id{0};
    std::string workload_id;
    std::string model_id;
    IModelHandle* model_handle{nullptr};
    std::vector<Tensor> inputs;
    std::chrono::system_clock::time_point timestamp{std::chrono::system_clock::now()};
    int priority{0}; // 0 = nominal, higher = priority
    std::unordered_map<std::string, std::string> metadata;
    StreamCallback stream_callback{nullptr};
};

// Encapsulates the complete result of an inference execution
struct InferenceResult {
    uint64_t request_id{0};
    InferenceStatus status{InferenceStatus::Pending};
    std::optional<Error> error{std::nullopt};
    std::vector<Tensor> outputs;
    double latency_ms{0.0};
    std::chrono::system_clock::time_point completion_timestamp{std::chrono::system_clock::now()};
    std::unordered_map<std::string, double> diagnostics;
};

// Production-grade asynchronous AI inference backend interface
class IBackendEngine {
public:
    virtual ~IBackendEngine() = default;

    // Load and pre-allocate a model. Returns a unique handle.
    virtual Result<std::unique_ptr<IModelHandle>> load_model(const std::string& model_id, 
                                                             const std::string& model_path) = 0;

    // Query backend capabilities without RTTI or dynamic_cast
    virtual BackendCapabilities get_capabilities() const = 0;

    // Submit an inference request asynchronously. Returns request_id.
    virtual Result<uint64_t> submit(InferenceRequest request) = 0;

    // Poll current status of a submitted request.
    virtual Result<InferenceStatus> poll(uint64_t request_id) = 0;

    // Wait for request completion up to optional timeout.
    virtual Result<InferenceResult> wait(uint64_t request_id, 
                                          std::chrono::milliseconds timeout = std::chrono::milliseconds::max()) = 0;

    // Cancel an in-flight or queued request.
    virtual Result<void> cancel(uint64_t request_id) = 0;

    // Retrieve final result for a request.
    virtual Result<InferenceResult> get_result(uint64_t request_id) = 0;

    // Synchronous convenience wrapper implemented via submit() + wait().
    virtual Result<void> infer(IModelHandle* active_handle, 
                               std::span<const Tensor> inputs, 
                               std::span<Tensor> outputs);
};

inline Result<void> IBackendEngine::infer(IModelHandle* active_handle, 
                                          std::span<const Tensor> inputs, 
                                          std::span<Tensor> outputs) {
    if (!active_handle) return Error(ErrorCode::invalid_argument, "Null model handle");

    InferenceRequest req;
    req.model_handle = active_handle;
    req.model_id = active_handle->get_id();
    for (const auto& in : inputs) {
        req.inputs.push_back(in);
    }

    auto sub_res = submit(std::move(req));
    if (!sub_res) return sub_res.error();

    uint64_t req_id = sub_res.value();
    auto wait_res = wait(req_id);
    if (!wait_res) return wait_res.error();

    const auto& res = wait_res.value();
    if (res.error.has_value()) return res.error.value();

    for (size_t i = 0; i < outputs.size() && i < res.outputs.size(); ++i) {
        if (outputs[i].data.size_bytes() >= res.outputs[i].data.size_bytes()) {
            std::memcpy(outputs[i].data.data(), res.outputs[i].data.data(), res.outputs[i].data.size_bytes());
        }
    }

    return {};
}

} // namespace backend
} // namespace arise
