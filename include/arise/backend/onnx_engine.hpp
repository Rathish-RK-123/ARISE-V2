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
    ~ONNXEngine() override = default;

    Result<std::unique_ptr<IModelHandle>> load_model(const std::string& model_id, 
                                                     const std::string& model_path) override;

    Result<void> infer(IModelHandle* active_handle, 
                       std::span<const Tensor> inputs, 
                       std::span<Tensor> outputs) override;

private:
    Ort::Env env_;
    Ort::SessionOptions session_options_;
    Ort::MemoryInfo memory_info_;
};

} // namespace backend
} // namespace arise
