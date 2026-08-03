#include "arise/telemetry.hpp"

namespace arise {

TelemetryEngine::TelemetryEngine(std::unique_ptr<ISensorProvider> provider, std::shared_ptr<Logger> logger)
    : provider_(std::move(provider)), logger_(std::move(logger)) {
    // Initialize an empty snapshot marked unhealthy until first successful read
    latest_snapshot_.is_healthy = false;
    latest_snapshot_.timestamp = std::chrono::system_clock::now();
}

TelemetryEngine::~TelemetryEngine() {
    stop();
}

void TelemetryEngine::start() {
    if (running_.exchange(true)) {
        return; // Already running
    }
    logger_->log(LogLevel::info, "TelemetryEngine", "Starting 200ms telemetry loop");
    monitor_thread_ = std::thread(&TelemetryEngine::monitor_loop, this);
}

void TelemetryEngine::stop() {
    if (running_.exchange(false)) {
        if (monitor_thread_.joinable()) {
            monitor_thread_.join();
        }
        logger_->log(LogLevel::info, "TelemetryEngine", "Stopped telemetry loop");
    }
}

TelemetrySnapshot TelemetryEngine::get_latest_snapshot() const {
    std::shared_lock<std::shared_mutex> lock(snapshot_mutex_);
    return latest_snapshot_;
}

void TelemetryEngine::monitor_loop() {
    auto next_tick = std::chrono::steady_clock::now();
    const auto interval = std::chrono::milliseconds(200);

    while (running_) {
        TelemetrySnapshot snapshot;
        snapshot.timestamp = std::chrono::system_clock::now();
        snapshot.is_healthy = true;
        snapshot.source_metadata = provider_->get_metadata();

        auto temp = provider_->read_temperature();
        if (temp) {
            snapshot.current_temp_c = *temp;
        } else {
            snapshot.current_temp_c = 0.0;
            snapshot.is_healthy = false;
            logger_->log(LogLevel::error, "TelemetryEngine", "Failed to read temperature");
        }

        auto power = provider_->read_power();
        if (power) {
            snapshot.current_power_w = *power;
        } else {
            snapshot.current_power_w = 0.0;
            snapshot.is_healthy = false;
            logger_->log(LogLevel::error, "TelemetryEngine", "Failed to read power");
        }

        auto freq = provider_->read_cpu_freq();
        if (freq) {
            snapshot.cpu_freq_mhz = *freq;
        } else {
            snapshot.cpu_freq_mhz = 0.0;
            snapshot.is_healthy = false;
            logger_->log(LogLevel::error, "TelemetryEngine", "Failed to read CPU frequency");
        }

        auto throttle = provider_->read_throttle_status();
        if (throttle) {
            snapshot.is_throttled = *throttle;
        } else {
            snapshot.is_throttled = false;
            // Missing throttle status is often a normal condition (e.g. non-Pi platform)
            // It does not mark the snapshot unhealthy, but we log a warning once.
        }

        {
            std::unique_lock<std::shared_mutex> lock(snapshot_mutex_);
            latest_snapshot_ = snapshot;
        }

        next_tick += interval;
        // sleep_until handles potential delays/jitter by keeping the average rate correct
        std::this_thread::sleep_until(next_tick);
    }
}

} // namespace arise
