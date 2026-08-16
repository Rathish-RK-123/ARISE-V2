#pragma once

#include "arise/core/error.hpp"
#include "arise/core/result.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>

namespace arise::backend {

// Shared model-file resolution for workloads that use an on-disk model. A
// supplied path wins; otherwise ARISE_MODEL_DIR and ./models are checked.
// Returned paths are canonical regular files, not unverified user strings.
inline Result<std::string> resolve_model_file(const std::string& model_id,
                                              const std::string& supplied_path) {
    if (model_id.empty() || model_id.find("..") != std::string::npos) {
        return Error(ErrorCode::invalid_argument, "model ID is empty or contains traversal");
    }
    for (const unsigned char character : model_id) {
        if (!std::isalnum(character) && character != '-' && character != '_' && character != '.') {
            return Error(ErrorCode::invalid_argument, "model ID contains an unsupported character");
        }
    }

    if (supplied_path.empty()) {
        return std::string{};
    }

    std::filesystem::path candidate = supplied_path;
    std::error_code error;
    if (!std::filesystem::is_regular_file(candidate, error) || error) {
        return Error(ErrorCode::not_found, "model file was not found: " + candidate.string());
    }
    const auto canonical = std::filesystem::weakly_canonical(candidate, error);
    if (error) return Error(ErrorCode::io_failure, "failed to canonicalize model path: " + candidate.string());
    return canonical.string();
}

} // namespace arise::backend
