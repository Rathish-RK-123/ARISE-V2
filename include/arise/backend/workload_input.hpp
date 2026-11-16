#pragma once

#include "arise/backend/tensor.hpp"
#include "arise/contract.hpp"
#include "arise/core/result.hpp"

#include <functional>
#include <vector>

namespace arise::backend {

// A workload-owned producer returns fully owned tensors for one selected
// model. Runtime orchestration deliberately does not infer tensor names,
// encodings, or how a workload obtains its observations.
using WorkloadInputProvider = std::function<Result<std::vector<Tensor>>(const ModelSpec&)>;

} // namespace arise::backend
