#include "arise/safety.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

namespace arise {

// Production constructor: uses UniversalSensorProvider discovery, calls std::exit(100) by default
SafetyLayer::SafetyLayer(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                         std::shared_ptr<Logger> logger,
                         std::unique_ptr<sensors::ISensorProvider> sensor_provider,
                         ShutdownFn shutdown_fn)
    : daemon_bus_(std::move(daemon_bus)),
      logger_(std::move(logger)),
      sensor_provider_(sensor_provider ? std::move(sensor_provider)
                                        : std::make_unique<sensors::UniversalSensorProvider>()),
      shutdown_fn_(shutdown_fn ? std::move(shutdown_fn)
                               : [](int code) { std::exit(code); }) {
    temp_reader_ = [this]() {
        return read_temperature_sysfs();
    };
}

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
            if (daemon_bus_) {
                daemon_bus_->publish(DaemonEvent{DaemonEvent::Type::Shutdown});
            }

            // Spec-compliant exit code file for init systems (/run/arise/last_exit_code or $ARISE_RUN_DIR/last_exit_code)
            std::string run_dir = "/run/arise";
            if (const char* env = std::getenv("ARISE_RUN_DIR")) {
                run_dir = env;
            }
            std::error_code ec;
            std::filesystem::create_directories(run_dir, ec);
            std::ofstream marker(run_dir + "/last_exit_code");
            if (marker.is_open()) {
                marker << EXIT_CODE_SHUTDOWN << "\n";
            }

            // Hard exit via the injected shutdown function
            shutdown_fn_(EXIT_CODE_SHUTDOWN);
            return; // In case shutdown_fn_ doesn't actually exit (test mock)
        }

        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

double SafetyLayer::read_temperature_sysfs() const {
    if (!sensor_provider_) return 0.0;

    if (!sensor_provider_->has_temperature_sensor()) {
        if (!logged_no_sensor_ && logger_) {
            logger_->log(LogLevel::info, "SafetyLayer", "No thermal sensor discovered.");
            logged_no_sensor_ = true;
        }
        return 0.0;
    }

    auto temp_opt = sensor_provider_->read_temperature();
    if (temp_opt.has_value()) {
        return temp_opt.value();
    }

    // Sensor was discovered, but read failed (Case B) -> Fail-safe T_SHUTDOWN
    if (logger_) {
        logger_->log(LogLevel::error, "SafetyLayer", "Thermal sensor read failure.");
    }
    return T_SHUTDOWN;
}

} // namespace arise
