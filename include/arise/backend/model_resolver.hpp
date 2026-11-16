#pragma once

#include "arise/core/error.hpp"
#include "arise/core/result.hpp"

#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

namespace arise::backend {

#ifndef ARISE_DEFAULT_MODEL_DIR
#define ARISE_DEFAULT_MODEL_DIR "/var/lib/arise/models"
#endif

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

    std::vector<std::filesystem::path> candidates;

    if (!supplied_path.empty()) {
        candidates.push_back(supplied_path);
    }

    const char* env_dir = std::getenv("ARISE_MODEL_DIR");
    if (env_dir != nullptr && *env_dir != '\0') {
        candidates.push_back(std::filesystem::path(env_dir) / model_id);
        if (!supplied_path.empty()) {
            candidates.push_back(std::filesystem::path(env_dir) / std::filesystem::path(supplied_path).filename());
        }
    }

    std::filesystem::path default_dir(ARISE_DEFAULT_MODEL_DIR);
    candidates.push_back(default_dir / model_id);
    if (!supplied_path.empty()) {
        candidates.push_back(default_dir / std::filesystem::path(supplied_path).filename());
    }

    candidates.push_back(std::filesystem::path("models") / model_id);
    if (!supplied_path.empty()) {
        candidates.push_back(std::filesystem::path("models") / std::filesystem::path(supplied_path).filename());
        candidates.push_back(std::filesystem::path("models") / std::filesystem::path(supplied_path).relative_path());
    }

    std::string searched_paths;
    for (const auto& candidate : candidates) {
        if (candidate.empty()) continue;
        std::error_code error;
        if (std::filesystem::is_regular_file(candidate, error) && !error) {
            const auto canonical = std::filesystem::weakly_canonical(candidate, error);
            if (error) return Error(ErrorCode::io_failure, "failed to canonicalize model path: " + candidate.string());
            return canonical.string();
        }
        if (!searched_paths.empty()) searched_paths += ", ";
        searched_paths += candidate.string();
    }

    return Error(ErrorCode::not_found, "model file was not found for ID '" + model_id + "'. Searched candidates: [" + searched_paths + "]");
}

} // namespace arise::backend
