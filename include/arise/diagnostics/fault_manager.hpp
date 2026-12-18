#pragma once

// Detection bookkeeping, duplicate suppression, correlation and history.
// Thread safe: the executor, its stall watchdog and the daemon all report here.

#include "arise/diagnostics/fault.hpp"

#include <chrono>
#include <cstddef>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace arise {
class Logger;
}

namespace arise::diagnostics {

// Weak evidence that may help explain a later fault.
enum class Signal { MemoryPressure, CpuPressure, ThermalAdaptation, SensorFault, AllocationFailure, Timeout, ActivationResourceError };

class FaultManager {
public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;
    static constexpr std::chrono::seconds kCorrelationWindow{60};
    static constexpr std::uintmax_t kMaxHistoryBytes = 1024 * 1024;  // then rotated to <file>.1

    FaultManager(std::shared_ptr<Logger> logger, std::filesystem::path history,
                 Clock clock = [] { return std::chrono::steady_clock::now(); });

    // One continuous condition is one fault: repeats only raise `occurrences`.
    Fault raise(FaultCode code, const std::string& workload, const std::string& subsystem, const std::string& evidence);
    void signal(Signal what, const std::string& detail);
    void set_resolution(FaultCode code, const std::string& workload, Resolution resolution);
    // Closes whatever is still open when a workload is released, so that the
    // next activation records its faults afresh.
    void close_workload(const std::string& workload);
    // Recovery actions and verification results, for the history file.
    // A history line that is not about a fault, such as a proactive decision.
    void record_note(const std::string& event, const std::string& workload, const std::string& detail);
    void record_event(const std::string& event, FaultCode code, const std::string& workload,
                      const std::string& detail, int attempt = 0, long long elapsed_ms = 0);

    [[nodiscard]] std::optional<Fault> open_fault(FaultCode code, const std::string& workload) const;
    [[nodiscard]] std::size_t open_count() const;
    [[nodiscard]] std::filesystem::path history_path() const { return history_; }

private:
    [[nodiscard]] Diagnosis diagnose(FaultCode code) const;
    void append(const std::string& json_fields);

    std::shared_ptr<Logger> logger_;
    std::filesystem::path history_;
    Clock clock_;
    mutable std::mutex mutex_;
    std::uint64_t next_id_{1};
    std::map<std::pair<FaultCode, std::string>, Fault> open_;
    std::deque<std::pair<std::chrono::steady_clock::time_point, Signal>> signals_;
};

// History file shared by all diagnostics.
[[nodiscard]] std::filesystem::path default_history_path();

// Sustained kernel pressure (PSI). Missing files mean "not measured", never zero.
class PressureMonitor {
public:
    static constexpr double kMemorySomeAvg10 = 10.0;
    static constexpr double kCpuSomeAvg10 = 60.0;
    static constexpr int kSustainedSamples = 5;

    explicit PressureMonitor(std::filesystem::path root = "/proc/pressure") : root_(std::move(root)) {}
    // Call about once a second.
    void sample(FaultManager& faults, const std::string& workload);
    [[nodiscard]] static std::optional<double> some_avg10(const std::filesystem::path& file);

private:
    void track(FaultManager& faults, const std::string& workload, const char* file, double limit,
               FaultCode code, Signal signal, int& high, int& low);
    std::filesystem::path root_;
    int memory_high_{0}, memory_low_{0}, cpu_high_{0}, cpu_low_{0};
};

} // namespace arise::diagnostics
