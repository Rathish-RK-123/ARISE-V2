#pragma once
#include <stdexcept>
#include <string>
#include <utility>

namespace arise {

enum class ErrorCode {
    invalid_argument,
    parse_failure,
    not_found,
    already_exists,
    io_failure,
    init_failure,
    model_load_failure,
    runtime_execution_failure,
    cancelled,
    unavailable,
    timeout,
    invalid_input,
    resource_exhaustion
};

class Error final : public std::runtime_error {
public:
    Error(ErrorCode code, std::string message)
        : std::runtime_error(std::move(message)), code_(code) {}
    
    [[nodiscard]] ErrorCode code() const noexcept { return code_; }
    
private:
    ErrorCode code_;
};

} // namespace arise
