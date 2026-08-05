#include "arise/safety.hpp"

#include <cstdlib>
#include <fstream>
#include <string>

namespace arise {

// Production constructor: reads /sys/class/thermal, calls std::exit(100)
SafetyLayer::SafetyLayer(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                         std::shared_ptr<Logger> logger,
                         std::string thermal_zone_path)
    : daemon_bus_(std::move(daemon_bus)),
      logger_(std::move(logger)),
      thermal_zone_path_(std::move(thermal_zone_path)),
      temp_reader_([this]() { return read_temperature_sysfs(); }),
      shutdown_fn_([](int code) { std::exit(code); }) {}

// Test constructor: fully injectable
SafetyLayer::SafetyLayer(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                         std::shared_ptr<Logger> logger,
                         TempReaderFn temp_reader,
                         ShutdownFn shutdown_fn)
    : daemon_bus_(std::move(daemon_bus)),
      logger_(std::move(logger)),
      temp_reader_(std::move(temp_reader)),
      shutdown_fn_(std::move(shutdown_fn)) {}

SafetyLayer::~SafetyLayer() {
    stop();
}

void SafetyLayer::start() {
    if (running_) return;
    running_ = true;
    monitor_thread_ = std::thread(&SafetyLayer::monitor_loop, this);
    logger_->log(LogLevel::info, "SafetyLayer",
                 "Independent thermal safety monitor started");
}

void SafetyLayer::stop() {
    running_ = false;
    if (monitor_thread_.joinable()) {
        monitor_thread_.join();
    }
}

void SafetyLayer::monitor_loop() {
    while (running_) {
        double temp = temp_reader_();
        if (temp >= T_SHUTDOWN) {
            logger_->log(LogLevel::critical, "SafetyLayer",
                         "CRITICAL THERMAL TRIP (" + std::to_string(temp) +
                         "C). FORCING SHUTDOWN (Exit " +
                         std::to_string(EXIT_CODE_SHUTDOWN) + ").");

            // Publish shutdown event on the daemon bus.
            // This fires even if FSM/PolicyEngine/Calibration have failed,
            // because the SafetyLayer owns its own bus subscription independently.
            if (daemon_bus_) {
                daemon_bus_->publish(DaemonEvent{DaemonEvent::Type::Shutdown});
            }

            // Write marker file for init systems
            std::ofstream marker("/run/arise.shutdown");
            if (marker.is_open()) {
                auto now = std::chrono::system_clock::now();
                auto epoch = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
                marker << "thermal_shutdown=" << temp << "\n"
                       << "timestamp=" << epoch << "\n"
                       << "reason=SafetyLayer_T_SHUTDOWN_triggered\n";
            }

            // Hard exit via the injected shutdown function
            shutdown_fn_(EXIT_CODE_SHUTDOWN);
            return; // In case shutdown_fn_ doesn't actually exit (test mock)
        }

        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

double SafetyLayer::read_temperature_sysfs() const {
    std::ifstream file(thermal_zone_path_);
    if (!file.is_open()) {
        // Spec §9.1: sensor failure triggers SHUTDOWN
        logger_->log(LogLevel::error, "SafetyLayer",
                     "Cannot read thermal zone: " + thermal_zone_path_);
        return T_SHUTDOWN; // Fail-safe: treat unreadable sensor as critical
    }
    long millidegrees = 0;
    if (file >> millidegrees) {
        return static_cast<double>(millidegrees) / 1000.0;
    }
    return T_SHUTDOWN; // Fail-safe
}

} // namespace arise
