#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace arise {
namespace backend {

enum class DataType {
    Float32,
    Int8,
    UInt8,
    Int32,
    Int64,
    UTF8
};

struct Tensor {
    std::string name;
    std::vector<int64_t> shape;
    DataType data_type{DataType::Float32};
    std::span<uint8_t> data; // Non-owning view of the buffer
    std::shared_ptr<std::vector<uint8_t>> owning_buffer{nullptr}; // Optional owning storage for RAII memory lifecycle
};

} // namespace backend
} // namespace arise
