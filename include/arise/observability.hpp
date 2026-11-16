#pragma once

#include "arise/core/logger.hpp"
#include "arise/hardware/accelerator_inventory.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace arise {
namespace observability {

enum class DaemonHealthState {
    Starting,
    Healthy,
    Degraded,
    ResourceConstrained,
    HardwareLimited,
    Error,
    Stopping
};

std::string_view to_string(DaemonHealthState state);

struct StructuredLogEvent {
    int64_t timestamp_us{0};
    LogLevel level{LogLevel::info};
    DaemonHealthState health_state{DaemonHealthState::Starting};
    std::string workload_id;
    std::string model_id;
    std::string backend;
    std::string target;
    std::string event_name;
    std::string error_code;
    double current_temp_c{0.0};
    double current_power_w{0.0};
    bool resource_control_enforced{false};
    uint64_t memory_rss_bytes{0};

    std::string to_json() const;
};

struct DaemonMetricsSnapshot {
    DaemonHealthState health_state{DaemonHealthState::Starting};
    size_t workload_count{0};
    size_t active_workloads{0};
    uint64_t total_inferences{0};
    uint64_t total_errors{0};
    uint64_t total_cancellations{0};
    uint64_t total_adaptations{0};
    uint64_t total_recoveries{0};
    double avg_latency_ms{0.0};
    double current_cpu_freq_mhz{0.0};
    double current_temp_c{0.0};
    double current_power_w{0.0};
    uint64_t total_ram_mb{0};
    uint64_t available_ram_mb{0};
    bool resource_control_enforced{false};
    bool is_throttled{false};

    std::string to_json() const;
};

class ObservabilityManager {
public:
    static ObservabilityManager& instance();

    void set_health_state(DaemonHealthState state);
    DaemonHealthState health_state() const;

    void record_inference(double latency_ms);
    void record_error();
    void record_cancellation();
    void record_adaptation();
    void record_recovery();

    void update_telemetry(double temp_c, double power_w, double cpu_freq_mhz, bool throttled, bool resource_enforced);

    void record_log(LogLevel level, std::string_view component, std::string_view message,
                    std::string_view workload_id = "", std::string_view model_id = "");

    DaemonMetricsSnapshot snapshot() const;

    // Writes bounded JSON status and telemetry files to run_dir (e.g. /run/arise)
    bool export_status_json(const std::string& run_dir, const hardware::SystemHardwareInventory& hw_inv,
                            const std::string& active_model_id, const std::string& state) const;

private:
    ObservabilityManager() = default;

    mutable std::mutex mutex_;
    DaemonHealthState health_state_{DaemonHealthState::Starting};
    uint64_t total_inferences_{0};
    uint64_t total_errors_{0};
    uint64_t total_cancellations_{0};
    uint64_t total_adaptations_{0};
    uint64_t total_recoveries_{0};
    double total_latency_ms_{0.0};
    double current_temp_c_{0.0};
    double current_power_w_{0.0};
    double current_cpu_freq_mhz_{0.0};
    bool is_throttled_{false};
    bool resource_control_enforced_{false};

    static constexpr size_t kMaxLogHistory = 100;
    std::deque<StructuredLogEvent> log_history_;
};

} // namespace observability
} // namespace arise
