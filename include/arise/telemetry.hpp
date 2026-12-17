#pragma once

#include "arise/phase1.hpp"
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <atomic>
#include <mutex>
#include <shared_mutex>

namespace arise {

struct TelemetrySnapshot {
    std::chrono::system_clock::time_point timestamp;
    double current_temp_c;
    double current_power_w;
    double cpu_freq_mhz;
    bool is_throttled;
    bool is_healthy;
    std::string source_metadata;
    // Validity of the values above. A missing reading is never a measurement.
    bool has_temperature{false};
    bool has_power{false};
    std::uint64_t sequence{0};  // 0 until the first sample has been taken
};

class ISensorProvider {
public:
    virtual ~ISensorProvider() = default;

    virtual std::optional<double> read_temperature() = 0;
    virtual std::optional<double> read_power() = 0;
    virtual std::optional<double> read_cpu_freq() = 0;
    virtual std::optional<bool> read_throttle_status() = 0;
    virtual std::string get_metadata() const = 0;
    virtual bool has_temperature_sensor() const { return true; }
};

class TelemetryEngine {
public:
    TelemetryEngine(std::unique_ptr<ISensorProvider> provider, std::shared_ptr<Logger> logger);
    ~TelemetryEngine();

    void start();
    void stop();

    // Returns a copy of the latest snapshot in O(1) using shared read lock
    TelemetrySnapshot get_latest_snapshot() const;

private:
    void monitor_loop();

    std::unique_ptr<ISensorProvider> provider_;
    std::shared_ptr<Logger> logger_;

    std::atomic<bool> running_{false};
    std::thread monitor_thread_;

    mutable std::shared_mutex snapshot_mutex_;
    TelemetrySnapshot latest_snapshot_{};
};

} // namespace arise
