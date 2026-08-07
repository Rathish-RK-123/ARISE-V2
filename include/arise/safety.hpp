#pragma once

#include "arise/phase1.hpp"
#include "arise/daemon.hpp"
#include "arise/sensors/sensor_provider.hpp"
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <thread>

namespace arise {

// Callback type for reading temperature. Defaults to sysfs; tests inject fakes.
using TempReaderFn = std::function<double()>;

// Callback invoked when the SafetyLayer decides to force shutdown.
// Production wires this to std::exit(100); tests capture the call.
using ShutdownFn = std::function<void(int exit_code)>;

class SafetyLayer {
public:
    // Production constructor: uses sensor discovery (UniversalSensorProvider), calls std::exit(100) by default
    SafetyLayer(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                std::shared_ptr<Logger> logger,
                std::unique_ptr<sensors::ISensorProvider> sensor_provider = nullptr,
                ShutdownFn shutdown_fn = nullptr);

    // Test constructor: inject temperature reader and shutdown action
    SafetyLayer(std::shared_ptr<EventBus<DaemonEvent>> daemon_bus,
                std::shared_ptr<Logger> logger,
                TempReaderFn temp_reader,
                ShutdownFn shutdown_fn);

    ~SafetyLayer();

    void start();
    void stop();

    static constexpr double T_SHUTDOWN = 85.0;
    static constexpr int EXIT_CODE_SHUTDOWN = 100;

    double read_temperature_sysfs() const;

private:
    void monitor_loop();

    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;
    std::shared_ptr<Logger> logger_;
    std::unique_ptr<sensors::ISensorProvider> sensor_provider_;
    TempReaderFn temp_reader_;
    ShutdownFn shutdown_fn_;

    mutable bool logged_no_sensor_{false};
    std::atomic<bool> running_{false};
    std::thread monitor_thread_;
};

} // namespace arise
