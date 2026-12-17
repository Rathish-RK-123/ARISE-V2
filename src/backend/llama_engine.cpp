#include "arise/backend/llama_engine.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace arise {
namespace backend {

LlamaEngine::LlamaEngine() {
    worker_thread_ = std::thread(&LlamaEngine::worker_loop, this);
}

LlamaEngine::~LlamaEngine() {
    {
        // Changed under the mutex so the worker cannot miss the wake-up.
        std::lock_guard<std::mutex> lock(queue_mutex_);
        worker_running_ = false;
    }
    queue_cv_.notify_all();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

BackendCapabilities LlamaEngine::get_capabilities() const {
    BackendCapabilities caps;
    caps.supports_async = true;
    caps.supports_streaming = true;
    caps.supports_batching = true;
    caps.supports_quantization = true;
    caps.supported_tensor_formats = {"1D", "TokenSequence"};
    caps.supported_precisions = {DataType::Float32, DataType::Int32};
    caps.supported_devices = {"CPU", "GPU"};
    return caps;
}

Result<std::unique_ptr<IModelHandle>> LlamaEngine::load_model(const std::string& model_id, 
                                                               const std::string& model_path) {
    if (model_id.empty()) {
        return Error(ErrorCode::invalid_argument, "Model ID cannot be empty");
    }
    // Simulate llama_model_load_from_file context pre-allocation
    auto handle = std::make_unique<LlamaModelHandle>(model_id, (void*)0x1234, 4096, 512);
    return Result<std::unique_ptr<IModelHandle>>(std::move(handle));
}

Result<uint64_t> LlamaEngine::submit(InferenceRequest request) {
    std::lock_guard<std::mutex> lock(queue_mutex_);

    if (request.request_id == 0) {
        request.request_id = next_request_id_++;
    }

    uint64_t id = request.request_id;
    auto item = std::make_shared<RequestItem>();
    item->request = std::move(request);
    item->status = InferenceStatus::Pending;
    item->result.request_id = id;
    item->result.status = InferenceStatus::Pending;

    all_requests_[id] = item;

    // Priority ordering
    auto it = std::lower_bound(request_queue_.begin(), request_queue_.end(), item,
        [](const std::shared_ptr<RequestItem>& a, const std::shared_ptr<RequestItem>& b) {
            return a->request.priority > b->request.priority;
        });
    request_queue_.insert(it, item);

    queue_cv_.notify_one();
    return id;
}

Result<InferenceStatus> LlamaEngine::poll(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }
    return it->second->status;
}

Result<InferenceResult> LlamaEngine::wait(uint64_t request_id, std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }

    auto item = it->second;
    if (item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled) {
        return item->result;
    }

    if (timeout == std::chrono::milliseconds::max()) {
        item->cv.wait(lock, [&]() {
            return item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled;
        });
    } else {
        bool ok = item->cv.wait_for(lock, timeout, [&]() {
            return item->status == InferenceStatus::Completed || item->status == InferenceStatus::Failed || item->status == InferenceStatus::Cancelled;
        });
        if (!ok) {
            InferenceResult res;
            res.request_id = request_id;
            res.status = InferenceStatus::Timeout;
            res.error = Error(ErrorCode::timeout, "Inference request timed out");
            return res;
        }
    }

    return item->result;
}

Result<void> LlamaEngine::cancel(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }

    auto item = it->second;
    item->cancelled = true;
    if (item->status == InferenceStatus::Pending) {
        item->status = InferenceStatus::Cancelled;
        item->result.status = InferenceStatus::Cancelled;
        item->result.error = Error(ErrorCode::cancelled, "Request cancelled before execution");
        
        auto q_it = std::find(request_queue_.begin(), request_queue_.end(), item);
        if (q_it != request_queue_.end()) {
            request_queue_.erase(q_it);
        }
    } else if (item->status == InferenceStatus::Running) {
        item->status = InferenceStatus::Cancelled;
        item->result.status = InferenceStatus::Cancelled;
        item->result.error = Error(ErrorCode::cancelled, "LLM token generation cancelled");
    }
    item->cv.notify_all();
    return {};
}

Result<InferenceResult> LlamaEngine::get_result(uint64_t request_id) {
    return wait(request_id, std::chrono::milliseconds(0));
}

Result<void> LlamaEngine::infer(IModelHandle* active_handle, std::span<const Tensor> inputs, std::span<Tensor> outputs) {
    return IBackendEngine::infer(active_handle, inputs, outputs);
}

void LlamaEngine::worker_loop() {
    while (worker_running_) {
        std::shared_ptr<RequestItem> item;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this]() {
                return !request_queue_.empty() || !worker_running_;
            });

            if (!worker_running_ && request_queue_.empty()) {
                break;
            }

            item = request_queue_.front();
            request_queue_.erase(request_queue_.begin());
            item->status = InferenceStatus::Running;
            item->result.status = InferenceStatus::Running;
        }

        if (item->cancelled) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "Request cancelled");
            item->cv.notify_all();
            continue;
        }

        auto start_time = std::chrono::high_resolution_clock::now();

        // Simulate LLM Token Generation Loop with Streaming
        const std::vector<std::string> token_chunks = {
            "ARISE ", "Edge ", "Inference ", "Runtime ", "Active."
        };

        std::string full_response;
        bool generation_cancelled = false;

        for (size_t i = 0; i < token_chunks.size(); ++i) {
            if (item->cancelled) {
                generation_cancelled = true;
                break;
            }

            full_response += token_chunks[i];

            if (item->request.stream_callback) {
                InferenceResultPartial partial;
                partial.request_id = item->request.request_id;
                partial.step_index = i;
                partial.text_chunk = token_chunks[i];
                partial.is_final = (i == token_chunks.size() - 1);
                item->request.stream_callback(partial);
            }

            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        if (generation_cancelled) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Cancelled;
            item->result.status = InferenceStatus::Cancelled;
            item->result.error = Error(ErrorCode::cancelled, "LLM token generation cancelled");
            item->cv.notify_all();
            continue;
        }

        auto end_time = std::chrono::high_resolution_clock::now();
        double latency = std::chrono::duration<double, std::milli>(end_time - start_time).count();

        // Package generated response into output tensor
        auto text_buf = std::make_shared<std::vector<uint8_t>>(full_response.begin(), full_response.end());
        Tensor out_t;
        out_t.name = "output_tokens";
        out_t.shape = {1, static_cast<int64_t>(full_response.size())};
        out_t.data_type = DataType::UInt8;
        out_t.data = std::span<uint8_t>(text_buf->data(), text_buf->size());
        out_t.owning_buffer = text_buf;

        std::lock_guard<std::mutex> lock(queue_mutex_);
        item->status = InferenceStatus::Completed;
        item->result.status = InferenceStatus::Completed;
        item->result.outputs = {out_t};
        item->result.latency_ms = latency;
        item->result.completion_timestamp = std::chrono::system_clock::now();
        item->result.diagnostics["tokens_generated"] = static_cast<double>(token_chunks.size());
        item->result.diagnostics["latency_ms"] = latency;
        item->cv.notify_all();
    }
}

} // namespace backend
} // namespace arise
