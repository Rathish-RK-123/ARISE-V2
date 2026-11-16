#include "arise/core/logger.hpp"
#include <spdlog/spdlog.h>
#include <spdlog/async.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/sinks/basic_file_sink.h>

namespace arise {

class LoggerImpl {
public:
    LoggerImpl(LogLevel level) {
        spdlog::init_thread_pool(8192, 1);
        auto stdout_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
        std::vector<spdlog::sink_ptr> sinks {stdout_sink};
        
        try {
            auto file_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>("/var/log/arise/arise.log", true);
            sinks.push_back(file_sink);
        } catch (...) {
            try {
                auto fallback_sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>("arise.log", true);
                sinks.push_back(fallback_sink);
            } catch (...) {}
        }
        
        async_logger_ = std::make_shared<spdlog::async_logger>("arise", sinks.begin(), sinks.end(), spdlog::thread_pool(), spdlog::async_overflow_policy::block);
        
        spdlog::register_logger(async_logger_);
        async_logger_->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%n] [%^%l%$] [%t] %v");
        spdlog::flush_on(spdlog::level::info);
        set_minimum_level(level);
    }

    ~LoggerImpl() {
        spdlog::drop_all();
    }

    void log(LogLevel level, std::string_view component, std::string_view message) {
        std::string formatted = std::string("[") + std::string(component) + "] " + std::string(message);
        switch (level) {
            case LogLevel::trace: async_logger_->trace(formatted); break;
            case LogLevel::debug: async_logger_->debug(formatted); break;
            case LogLevel::info: async_logger_->info(formatted); break;
            case LogLevel::warning: async_logger_->warn(formatted); break;
            case LogLevel::error: async_logger_->error(formatted); break;
            case LogLevel::critical: async_logger_->critical(formatted); break;
        }
    }

    void set_minimum_level(LogLevel level) {
        switch (level) {
            case LogLevel::trace: async_logger_->set_level(spdlog::level::trace); break;
            case LogLevel::debug: async_logger_->set_level(spdlog::level::debug); break;
            case LogLevel::info: async_logger_->set_level(spdlog::level::info); break;
            case LogLevel::warning: async_logger_->set_level(spdlog::level::warn); break;
            case LogLevel::error: async_logger_->set_level(spdlog::level::err); break;
            case LogLevel::critical: async_logger_->set_level(spdlog::level::critical); break;
        }
    }

private:
    std::shared_ptr<spdlog::async_logger> async_logger_;
};

Logger::Logger(LogLevel level) : impl_(std::make_unique<LoggerImpl>(level)) {}

Logger::~Logger() = default;

void Logger::log(LogLevel level, std::string_view component, std::string_view message) {
    impl_->log(level, component, message);
}

void Logger::set_minimum_level(LogLevel level) {
    impl_->set_minimum_level(level);
}

} // namespace arise
