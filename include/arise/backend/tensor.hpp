#pragma once

#include <cstdint>
#include <vector>
#include <span>
#include <string>

namespace arise {
namespace backend {

enum class DataType {
    Float32,
    Int8,
    UInt8,
    Int32
};

struct Tensor {
    std::string name;
    std::vector<int64_t> shape;
    DataType data_type;
    std::span<uint8_t> data; // Non-owning view of the buffer
};

} // namespace backend
} // namespace arise
