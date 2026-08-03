#pragma once

#include "arise/backend/tensor.hpp"
#include "arise/core/error.hpp"
#include "arise/core/result.hpp"

#include <memory>
#include <string>
#include <span>

namespace arise {
namespace backend {

// Abstract handle for a loaded model/interpreter
class IModelHandle {
public:
    virtual ~IModelHandle() = default;
    virtual const std::string& get_id() const = 0;
};

// Abstract interface for an AI inference engine (TFLite, ONNX, etc.)
class IBackendEngine {
public:
    virtual ~IBackendEngine() = default;

    // Load and pre-allocate a model. Returns a unique handle.
    virtual Result<std::unique_ptr<IModelHandle>> load_model(const std::string& model_id, 
                                                             const std::string& model_path) = 0;

    // Execute inference on the currently active model handle.
    // Inputs must map exactly to the model's required inputs.
    // Outputs will be populated by the engine.
    virtual Result<void> infer(IModelHandle* active_handle, 
                               std::span<const Tensor> inputs, 
                               std::span<Tensor> outputs) = 0;
};

} // namespace backend
} // namespace arise
