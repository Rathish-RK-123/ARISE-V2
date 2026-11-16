#pragma once

#include "arise/wal/plugin_abi.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace arise::wal::input_detail {

inline std::optional<std::string> json_string_field(const char* json, const std::string_view field) {
    if (json == nullptr) return std::nullopt;
    const std::string value(json);
    const std::string key = "\"" + std::string(field) + "\"";
    const auto key_position = value.find(key);
    if (key_position == std::string::npos) return std::nullopt;
    const auto colon = value.find(':', key_position + key.size());
    if (colon == std::string::npos) return std::nullopt;
    const auto first_quote = value.find('"', colon + 1);
    if (first_quote == std::string::npos) return std::nullopt;
    const auto second_quote = value.find('"', first_quote + 1);
    if (second_quote == std::string::npos) return std::nullopt;
    return value.substr(first_quote + 1, second_quote - first_quote - 1);
}

inline std::optional<std::string> configured_existing_file(const char* json, const std::string_view field,
                                                           const char* environment_name,
                                                           const std::vector<std::filesystem::path>& defaults) {
    if (const auto configured = json_string_field(json, field); configured && !configured->empty()) {
        return std::filesystem::is_regular_file(*configured) ? configured : std::nullopt;
    }
    if (const char* environment = std::getenv(environment_name); environment != nullptr && *environment != '\0') {
        return std::filesystem::is_regular_file(environment) ? std::optional<std::string>(environment) : std::nullopt;
    }
    for (const auto& candidate : defaults) {
        if (std::filesystem::is_regular_file(candidate)) return candidate.string();
    }
    return std::nullopt;
}

inline bool read_file_bytes(const std::string& path, std::vector<uint8_t>* bytes) {
    if (bytes == nullptr) return false;
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    bytes->assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !bytes->empty();
}

inline bool read_csv_row(const std::string& path, const size_t expected_values, std::vector<float>* values) {
    if (values == nullptr || expected_values == 0) return false;
    std::ifstream file(path);
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line.front() == '#') continue;
        std::vector<float> parsed;
        size_t begin = 0;
        while (begin <= line.size()) {
            const size_t end = line.find(',', begin);
            const std::string field = line.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
            char* conversion_end = nullptr;
            errno = 0;
            const float value = std::strtof(field.c_str(), &conversion_end);
            if (conversion_end != field.c_str() && *conversion_end == '\0' && errno != ERANGE) parsed.push_back(value);
            if (end == std::string::npos) break;
            begin = end + 1;
        }
        if (parsed.size() == expected_values) {
            *values = std::move(parsed);
            return true;
        }
    }
    return false;
}

inline int allocate_single_tensor(CWorkloadInputs* out_inputs, const char* name, const int data_type,
                                  const std::vector<int64_t>& shape, const void* data, const size_t data_size) {
    if (out_inputs == nullptr || name == nullptr || shape.empty() || data == nullptr || data_size == 0) return -1;
    *out_inputs = {};
    auto* tensors = static_cast<CTensor*>(std::calloc(1, sizeof(CTensor)));
    auto* copied_shape = static_cast<int64_t*>(std::malloc(shape.size() * sizeof(int64_t)));
    auto* copied_data = std::malloc(data_size);
    if (tensors == nullptr || copied_shape == nullptr || copied_data == nullptr) {
        std::free(tensors);
        std::free(copied_shape);
        std::free(copied_data);
        return -1;
    }
    std::memcpy(copied_shape, shape.data(), shape.size() * sizeof(int64_t));
    std::memcpy(copied_data, data, data_size);
    tensors[0] = {name, copied_shape, shape.size(), data_type, copied_data, data_size};
    out_inputs->tensors = tensors;
    out_inputs->num_tensors = 1;
    return 0;
}

inline void free_workload_inputs(CWorkloadInputs* inputs) {
    if (inputs == nullptr) return;
    for (size_t index = 0; index < inputs->num_tensors; ++index) {
        std::free(const_cast<int64_t*>(inputs->tensors[index].shape));
        std::free(inputs->tensors[index].data);
    }
    std::free(inputs->tensors);
    *inputs = {};
}

} // namespace arise::wal::input_detail
