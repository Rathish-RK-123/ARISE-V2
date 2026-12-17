#pragma once

// Runtime health check for the CPU temperature sensor. It detects one fault
// family only (the sensor cannot be trusted); it is not general self-diagnosis.

#include <chrono>
#include <cmath>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>

namespace arise::diagnostics {

enum class SensorFault { None, Unavailable, OutOfRange, ImplausibleStep };

inline const char* to_string(SensorFault fault) {
    switch (fault) {
        case SensorFault::None: return "NONE";
        case SensorFault::Unavailable: return "SENSOR_UNAVAILABLE";
        case SensorFault::OutOfRange: return "SENSOR_OUT_OF_RANGE";
        case SensorFault::ImplausibleStep: return "SENSOR_IMPLAUSIBLE_STEP";
    }
    return "UNKNOWN";
}

struct DiagnosticRecord {
    bool raised{false};  // true: fault raised; false: cleared
    SensorFault fault{SensorFault::None};
    double confidence{0.0};  // share of bad samples in the evidence window
    std::size_t bad_samples{0};
    std::size_t window_samples{0};
    std::optional<double> observed_c;
    std::optional<double> last_good_c;
};

class ThermalSensorMonitor {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr double kMinPlausibleC = -20.0;
    static constexpr double kMaxPlausibleC = 125.0;
    static constexpr double kMaxStepC = 15.0;
    static constexpr std::chrono::seconds kStepWindow{2};
    static constexpr std::size_t kRaiseAfter = 3;
    static constexpr std::size_t kClearAfter = 10;
    static constexpr std::size_t kWindow = 10;

    // Feed one telemetry sample. Returns a record only when the fault state changes.
    std::optional<DiagnosticRecord> observe(std::optional<double> temperature_c, Clock::time_point now) {
        const SensorFault sample = classify(temperature_c, now);
        if (sample == SensorFault::None) {
            last_good_c_ = temperature_c;
            last_good_at_ = now;
            ++good_run_;
            bad_run_ = 0;
        } else {
            ++bad_run_;
            good_run_ = 0;
        }
        window_.push_back(sample != SensorFault::None);
        if (window_.size() > kWindow) window_.pop_front();

        if (active_ == SensorFault::None && bad_run_ >= kRaiseAfter) {
            active_ = sample;
            return record(true, sample, temperature_c);
        }
        if (active_ != SensorFault::None && good_run_ >= kClearAfter) {
            const auto cleared = active_;
            active_ = SensorFault::None;
            return record(false, cleared, temperature_c);
        }
        return std::nullopt;
    }

    [[nodiscard]] SensorFault active_fault() const noexcept { return active_; }

private:
    [[nodiscard]] SensorFault classify(std::optional<double> value, Clock::time_point now) const {
        if (!value) return SensorFault::Unavailable;
        if (!std::isfinite(*value) || *value < kMinPlausibleC || *value > kMaxPlausibleC) return SensorFault::OutOfRange;
        if (last_good_c_ && now - last_good_at_ <= kStepWindow && std::abs(*value - *last_good_c_) > kMaxStepC) {
            return SensorFault::ImplausibleStep;
        }
        return SensorFault::None;
    }

    [[nodiscard]] DiagnosticRecord record(bool raised, SensorFault fault, std::optional<double> observed) const {
        std::size_t bad = 0;
        for (const bool is_bad : window_) bad += is_bad ? 1 : 0;
        const double share = static_cast<double>(bad) / static_cast<double>(window_.size());
        return {raised, fault, raised ? share : 1.0 - share, bad, window_.size(), observed, last_good_c_};
    }

    std::deque<bool> window_;
    std::optional<double> last_good_c_;
    Clock::time_point last_good_at_{};
    std::size_t bad_run_{0};
    std::size_t good_run_{0};
    SensorFault active_{SensorFault::None};
};

// One JSON object per line, appended so that records survive restarts.
inline bool append_record(const std::filesystem::path& path, const DiagnosticRecord& r, const std::string& response) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::app);
    if (!out) return false;
    const auto number = [&out](const std::optional<double>& v) {
        if (v && std::isfinite(*v)) out << *v;
        else out << "null";
    };
    const auto epoch_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::system_clock::now().time_since_epoch()).count();
    out << "{\"time_ms\":" << epoch_ms << ",\"component\":\"cpu_temperature_sensor\""
        << ",\"event\":\"" << (r.raised ? "fault_raised" : "fault_cleared") << "\""
        << ",\"fault\":\"" << to_string(r.fault) << "\""
        << ",\"severity\":\"" << (r.raised ? "high" : "info") << "\""
        << ",\"confidence\":" << r.confidence
        << ",\"bad_samples\":" << r.bad_samples << ",\"window_samples\":" << r.window_samples
        << ",\"observed_c\":";
    number(r.observed_c);
    out << ",\"last_good_c\":";
    number(r.last_good_c);
    out << ",\"response\":\"" << response << "\"}\n";
    return out.good();
}

} // namespace arise::diagnostics
