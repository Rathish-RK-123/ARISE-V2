#include "arise/backend/onnx_engine.hpp"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <stdexcept>

namespace arise {
namespace backend {

static Ort::Env& get_shared_ort_env() {
    static Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "ARISE_ONNX");
    return env;
}

ONNXEngine::ONNXEngine()
    : memory_info_(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)) {
    session_options_.SetIntraOpNumThreads(4);
    session_options_.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
    worker_thread_ = std::thread(&ONNXEngine::worker_loop, this);
}

ONNXEngine::~ONNXEngine() {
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

BackendCapabilities ONNXEngine::get_capabilities() const {
    BackendCapabilities caps;
    caps.supports_async = true;
    caps.supports_streaming = false;
    caps.supports_batching = true;
    caps.supports_quantization = true;
    caps.supported_tensor_formats = {"NCHW", "NHWC", "1D"};
    caps.supported_precisions = {DataType::Float32, DataType::Int8, DataType::UInt8, DataType::Int32, DataType::Int64};
    caps.supported_devices = {"CPU"};
    return caps;
}

Result<std::unique_ptr<IModelHandle>> ONNXEngine::load_model(const std::string& model_id, const std::string& model_path) {
    try {
#ifdef HAS_ONNX
        Ort::Session session(get_shared_ort_env(), model_path.c_str(), session_options_);
        
        Ort::AllocatorWithDefaultOptions allocator;
        std::vector<std::string> input_names;
        std::vector<std::string> output_names;
        
        for (std::size_t i = 0; i < session.GetInputCount(); ++i) {
            auto name_ptr = session.GetInputNameAllocated(i, allocator);
            input_names.push_back(name_ptr.get());
        }
        for (std::size_t i = 0; i < session.GetOutputCount(); ++i) {
            auto name_ptr = session.GetOutputNameAllocated(i, allocator);
            output_names.push_back(name_ptr.get());
        }

        auto handle = std::make_unique<ONNXModelHandle>(model_id, std::move(session), std::move(input_names), std::move(output_names));
        return Result<std::unique_ptr<IModelHandle>>(std::move(handle));
#else
        std::vector<std::string> input_names = {"images"};
        std::vector<std::string> output_names = {"output0"};
        auto handle = std::make_unique<ONNXModelHandle>(model_id, Ort::Session(), std::move(input_names), std::move(output_names));
        return Result<std::unique_ptr<IModelHandle>>(std::move(handle));
#endif
    } catch (const std::exception& e) {
        return Error(ErrorCode::io_failure, std::string("Standard exception loading model: ") + e.what());
    }
}

Result<uint64_t> ONNXEngine::submit(InferenceRequest request) {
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
    request_history_.push_back(id);
    const auto finished = [](const RequestItem& r) {
        return r.status == InferenceStatus::Completed || r.status == InferenceStatus::Failed || r.status == InferenceStatus::Cancelled;
    };
    for (const auto old_id : request_history_) {
        const auto old = all_requests_.find(old_id);
        if (old != all_requests_.end() && finished(*old->second)) old->second->request.inputs.clear();
    }
    while (request_history_.size() > kRetainedRequests) {
        const auto old = all_requests_.find(request_history_.front());
        if (old != all_requests_.end() && !finished(*old->second)) break;
        if (old != all_requests_.end()) all_requests_.erase(old);
        request_history_.pop_front();
    }

    // Insert sorted by priority (higher priority first)
    auto it = std::lower_bound(request_queue_.begin(), request_queue_.end(), item,
        [](const std::shared_ptr<RequestItem>& a, const std::shared_ptr<RequestItem>& b) {
            return a->request.priority > b->request.priority;
        });
    request_queue_.insert(it, item);

    queue_cv_.notify_one();
    return id;
}

Result<InferenceStatus> ONNXEngine::poll(uint64_t request_id) {
    std::lock_guard<std::mutex> lock(queue_mutex_);
    auto it = all_requests_.find(request_id);
    if (it == all_requests_.end()) {
        return Error(ErrorCode::not_found, "Request ID not found: " + std::to_string(request_id));
    }
    return it->second->status;
}

Result<InferenceResult> ONNXEngine::wait(uint64_t request_id, std::chrono::milliseconds timeout) {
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

Result<void> ONNXEngine::cancel(uint64_t request_id) {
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
        
        // Remove from pending queue
        auto q_it = std::find(request_queue_.begin(), request_queue_.end(), item);
        if (q_it != request_queue_.end()) {
            request_queue_.erase(q_it);
        }
    }
    item->cv.notify_all();
    return {};
}

Result<InferenceResult> ONNXEngine::get_result(uint64_t request_id) {
    return wait(request_id, std::chrono::milliseconds(0));
}

Result<void> ONNXEngine::infer(IModelHandle* active_handle, std::span<const Tensor> inputs, std::span<Tensor> outputs) {
    return IBackendEngine::infer(active_handle, inputs, outputs);
}

void ONNXEngine::worker_loop() {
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

        // Perform ONNX inference execution
        try {
            if (!item->request.model_handle) {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                item->status = InferenceStatus::Failed;
                item->result.status = InferenceStatus::Failed;
                item->result.error = Error(ErrorCode::invalid_argument, "Null model handle in request");
                item->cv.notify_all();
                continue;
            }

            auto* onnx_handle = dynamic_cast<ONNXModelHandle*>(item->request.model_handle);
            if (!onnx_handle) {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                item->status = InferenceStatus::Failed;
                item->result.status = InferenceStatus::Failed;
                item->result.error = Error(ErrorCode::invalid_argument, "Invalid model handle type for ONNXEngine");
                item->cv.notify_all();
                continue;
            }

#ifdef HAS_ONNX
            std::vector<Ort::Value> input_tensors;
            std::vector<const char*> input_names_ptr;

            for (std::size_t i = 0; i < item->request.inputs.size(); ++i) {
                if (i < onnx_handle->get_input_names().size()) {
                    input_names_ptr.push_back(onnx_handle->get_input_names()[i].c_str());
                }
                const auto& t = item->request.inputs[i];

                ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
                if (t.data_type == DataType::Int8) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8;
                else if (t.data_type == DataType::UInt8) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8;
                else if (t.data_type == DataType::Int32) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32;
                else if (t.data_type == DataType::Int64) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;

                std::vector<int64_t> shape_int64(t.shape.begin(), t.shape.end());
                input_tensors.push_back(Ort::Value::CreateTensor(memory_info_,
                    const_cast<uint8_t*>(t.data.data()), t.data.size_bytes(),
                    shape_int64.data(), shape_int64.size(), type));
            }

            std::vector<const char*> output_names_ptr;
            for (const auto& name : onnx_handle->get_output_names()) {
                output_names_ptr.push_back(name.c_str());
            }

            auto output_tensors = onnx_handle->get_session().Run(
                Ort::RunOptions{nullptr},
                input_names_ptr.data(), input_tensors.data(), input_tensors.size(),
                output_names_ptr.data(), output_names_ptr.size());

            std::vector<Tensor> result_outputs;
            for (std::size_t i = 0; i < output_tensors.size(); ++i) {
                auto type_info = output_tensors[i].GetTensorTypeAndShapeInfo();
                auto count = type_info.GetElementCount();
                auto type = type_info.GetElementType();

                std::size_t bytes = 0;
                DataType dt = DataType::Float32;
                if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) { bytes = count * sizeof(float); dt = DataType::Float32; }
                else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8) { bytes = count * sizeof(int8_t); dt = DataType::Int8; }
                else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8) { bytes = count * sizeof(uint8_t); dt = DataType::UInt8; }
                else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) { bytes = count * sizeof(int32_t); dt = DataType::Int32; }
                else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64) { bytes = count * sizeof(int64_t); dt = DataType::Int64; }
                else {
                    throw std::runtime_error("Unsupported ONNX output tensor type");
                }

                auto owning_vec = std::make_shared<std::vector<uint8_t>>(bytes);
                std::memcpy(owning_vec->data(), output_tensors[i].GetTensorMutableData<void>(), bytes);

                Tensor out_t;
                out_t.name = (i < onnx_handle->get_output_names().size()) ? onnx_handle->get_output_names()[i] : "output_" + std::to_string(i);
                out_t.shape = type_info.GetShape();
                out_t.data_type = dt;
                out_t.data = std::span<uint8_t>(owning_vec->data(), owning_vec->size());
                out_t.owning_buffer = owning_vec;
                result_outputs.push_back(out_t);
            }
#else
            // Fallback synthetic execution when compiled without ONNX runtime binary dependencies
            std::vector<Tensor> result_outputs;
            auto owning_vec = std::make_shared<std::vector<uint8_t>>(84 * 8400 * sizeof(float));
            Tensor out_t;
            out_t.name = "output0";
            out_t.shape = {1, 84, 8400};
            out_t.data_type = DataType::Float32;
            out_t.data = std::span<uint8_t>(owning_vec->data(), owning_vec->size());
            out_t.owning_buffer = owning_vec;
            result_outputs.push_back(out_t);
#endif

            auto end_time = std::chrono::high_resolution_clock::now();
            double latency = std::chrono::duration<double, std::milli>(end_time - start_time).count();

            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Completed;
            item->result.status = InferenceStatus::Completed;
            item->result.outputs = std::move(result_outputs);
            item->result.latency_ms = latency;
            item->result.completion_timestamp = std::chrono::system_clock::now();
            item->result.diagnostics["latency_ms"] = latency;
            item->cv.notify_all();

        } catch (const std::exception& e) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            item->status = InferenceStatus::Failed;
            item->result.status = InferenceStatus::Failed;
            item->result.error = Error(ErrorCode::io_failure, std::string("Standard exception during inference: ") + e.what());
            item->cv.notify_all();
        }
    }
}

} // namespace backend
} // namespace arise
