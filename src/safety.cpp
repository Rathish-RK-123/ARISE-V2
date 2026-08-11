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
    if (monitor_thread_.joinable()) return;
    logger_->log(LogLevel::info, "SafetyLayer",
                 "Independent thermal safety monitor started");
    monitor_thread_ = std::jthread(&SafetyLayer::monitor_loop, this);
}

void SafetyLayer::stop() {
    if (monitor_thread_.joinable()) {
        monitor_thread_.request_stop();
        monitor_thread_.join();
    }
}

void SafetyLayer::monitor_loop(std::stop_token stoken) {
    while (!stoken.stop_requested()) {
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
            } else {
                std::error_code ec;
                std::filesystem::create_directories("/run/arise", ec);
                std::ofstream test_file("/run/arise/.perm_test");
                if (test_file.is_open()) {
                    test_file.close();
                    std::filesystem::remove("/run/arise/.perm_test", ec);
                } else {
                    run_dir = "/tmp/arise";
                }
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

        // Sleep in 50ms intervals checking for stop_requested for responsive clean shutdown
        for (int i = 0; i < 20; ++i) {
            if (stoken.stop_requested()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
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
