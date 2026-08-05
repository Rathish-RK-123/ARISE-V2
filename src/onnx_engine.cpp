#include "arise/backend/onnx_engine.hpp"
#include <cstring>

namespace arise {
namespace backend {

ONNXEngine::ONNXEngine()
    : env_(ORT_LOGGING_LEVEL_WARNING, "ARISE_ONNX"),
      memory_info_(Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault)) {
    session_options_.SetIntraOpNumThreads(4);
    session_options_.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
}

Result<std::unique_ptr<IModelHandle>> ONNXEngine::load_model(const std::string& model_id, const std::string& model_path) {
    try {
        Ort::Session session(env_, model_path.c_str(), session_options_);
        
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
    } catch (const Ort::Exception& e) {
        return Error(ErrorCode::io_failure, std::string("ONNX Runtime error: ") + e.what());
    } catch (const std::exception& e) {
        return Error(ErrorCode::io_failure, std::string("Standard exception loading model: ") + e.what());
    }
}

Result<void> ONNXEngine::infer(IModelHandle* active_handle, std::span<const Tensor> inputs, std::span<Tensor> outputs) {
    if (!active_handle) return Error(ErrorCode::invalid_argument, "Null model handle");
    
    auto* onnx_handle = dynamic_cast<ONNXModelHandle*>(active_handle);
    if (!onnx_handle) return Error(ErrorCode::invalid_argument, "Invalid model handle type");

    try {
        std::vector<Ort::Value> input_tensors;
        std::vector<const char*> input_names_ptr;
        for (std::size_t i = 0; i < inputs.size(); ++i) {
            input_names_ptr.push_back(onnx_handle->get_input_names()[i].c_str());
            const auto& t = inputs[i];
            
            ONNXTensorElementDataType type = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
            if (t.data_type == DataType::Int8) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8;
            else if (t.data_type == DataType::UInt8) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8;
            else if (t.data_type == DataType::Int32) type = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32;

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

        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (i >= output_tensors.size()) break;
            auto type_info = output_tensors[i].GetTensorTypeAndShapeInfo();
            auto count = type_info.GetElementCount();
            auto type = type_info.GetElementType();
            
            std::size_t bytes = 0;
            if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) bytes = count * sizeof(float);
            else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT8) bytes = count * sizeof(int8_t);
            else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8) bytes = count * sizeof(uint8_t);
            else if (type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT32) bytes = count * sizeof(int32_t);

            if (bytes <= outputs[i].data.size_bytes()) {
                std::memcpy(outputs[i].data.data(), output_tensors[i].GetTensorMutableData<void>(), bytes);
            } else {
                return Error(ErrorCode::invalid_argument, "Output tensor buffer too small");
            }
        }
        
        return {};
    } catch (const Ort::Exception& e) {
        return Error(ErrorCode::io_failure, std::string("ONNX Runtime inference error: ") + e.what());
    } catch (const std::exception& e) {
        return Error(ErrorCode::io_failure, std::string("Standard exception during inference: ") + e.what());
    }
}

} // namespace backend
} // namespace arise
