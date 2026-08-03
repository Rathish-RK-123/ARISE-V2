#pragma once
#include <string_view>
#include <memory>

namespace arise {

enum class LogLevel { trace, debug, info, warning, error, critical };

class LoggerImpl; // Forward declaration

class Logger final {
public:
    explicit Logger(LogLevel level = LogLevel::info);
    ~Logger();

    // Delete copy/move to simplify PIMPL
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;
    Logger(Logger&&) = delete;
    Logger& operator=(Logger&&) = delete;

    void log(LogLevel level, std::string_view component, std::string_view message);
    void set_minimum_level(LogLevel level);

private:
    std::unique_ptr<LoggerImpl> impl_;
};

} // namespace arise
