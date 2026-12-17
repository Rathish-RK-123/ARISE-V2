#include "arise/observability.hpp"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace arise {
namespace observability {

namespace {
// Unmeasured values are NaN and are reported as JSON null.
std::string measured(double value) {
    if (!std::isfinite(value)) return "null";
    std::ostringstream ss;
    ss << value;
    return ss.str();
}
} // namespace

std::string_view to_string(DaemonHealthState state) {
    switch (state) {
        case DaemonHealthState::Starting: return "STARTING";
        case DaemonHealthState::Healthy: return "HEALTHY";
        case DaemonHealthState::Degraded: return "DEGRADED";
        case DaemonHealthState::ResourceConstrained: return "RESOURCE_CONSTRAINED";
        case DaemonHealthState::HardwareLimited: return "HARDWARE_LIMITED";
        case DaemonHealthState::Error: return "ERROR";
        case DaemonHealthState::Stopping: return "STOPPING";
    }
    return "UNKNOWN";
}

std::string StructuredLogEvent::to_json() const {
    std::ostringstream ss;
    ss << "{\n"
       << "  \"timestamp_us\": " << timestamp_us << ",\n"
       << "  \"level\": \"" << static_cast<int>(level) << "\",\n"
       << "  \"health_state\": \"" << to_string(health_state) << "\",\n"
       << "  \"workload_id\": \"" << workload_id << "\",\n"
       << "  \"model_id\": \"" << model_id << "\",\n"
       << "  \"backend\": \"" << backend << "\",\n"
       << "  \"target\": \"" << target << "\",\n"
       << "  \"event\": \"" << event_name << "\",\n"
       << "  \"error_code\": \"" << error_code << "\",\n"
       << "  \"temp_c\": " << current_temp_c << ",\n"
       << "  \"power_w\": " << current_power_w << ",\n"
       << "  \"resource_control_enforced\": " << (resource_control_enforced ? "true" : "false") << "\n"
       << "}";
    return ss.str();
}

std::string DaemonMetricsSnapshot::to_json() const {
    std::ostringstream ss;
    ss << "{\n"
       << "  \"health_state\": \"" << to_string(health_state) << "\",\n"
       << "  \"workload_count\": " << workload_count << ",\n"
       << "  \"active_workloads\": " << active_workloads << ",\n"
       << "  \"total_inferences\": " << total_inferences << ",\n"
       << "  \"total_errors\": " << total_errors << ",\n"
       << "  \"total_cancellations\": " << total_cancellations << ",\n"
       << "  \"total_adaptations\": " << total_adaptations << ",\n"
       << "  \"total_recoveries\": " << total_recoveries << ",\n"
       << "  \"avg_latency_ms\": " << avg_latency_ms << ",\n"
       << "  \"current_temp_c\": " << current_temp_c << ",\n"
       << "  \"current_power_w\": " << current_power_w << ",\n"
       << "  \"resource_control_enforced\": " << (resource_control_enforced ? "true" : "false") << ",\n"
       << "  \"is_throttled\": " << (is_throttled ? "true" : "false") << "\n"
       << "}";
    return ss.str();
}

ObservabilityManager& ObservabilityManager::instance() {
    static ObservabilityManager instance_;
    return instance_;
}

void ObservabilityManager::set_health_state(DaemonHealthState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    health_state_ = state;
}

DaemonHealthState ObservabilityManager::health_state() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return health_state_;
}

void ObservabilityManager::record_inference(double latency_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    total_inferences_++;
    total_latency_ms_ += latency_ms;
}

void ObservabilityManager::record_error() {
    std::lock_guard<std::mutex> lock(mutex_);
    total_errors_++;
    health_state_ = DaemonHealthState::Error;
}

void ObservabilityManager::record_cancellation() {
    std::lock_guard<std::mutex> lock(mutex_);
    total_cancellations_++;
}

void ObservabilityManager::record_adaptation() {
    std::lock_guard<std::mutex> lock(mutex_);
    total_adaptations_++;
    if (health_state_ == DaemonHealthState::Healthy) {
        health_state_ = DaemonHealthState::Degraded;
    }
}

void ObservabilityManager::record_recovery() {
    std::lock_guard<std::mutex> lock(mutex_);
    total_recoveries_++;
    if (health_state_ == DaemonHealthState::Degraded || health_state_ == DaemonHealthState::ResourceConstrained) {
        health_state_ = DaemonHealthState::Healthy;
    }
}

void ObservabilityManager::update_telemetry(double temp_c, double power_w, double cpu_freq_mhz, bool throttled, bool resource_enforced) {
    std::lock_guard<std::mutex> lock(mutex_);
    current_temp_c_ = temp_c;
    current_power_w_ = power_w;
    current_cpu_freq_mhz_ = cpu_freq_mhz;
    is_throttled_ = throttled;
    resource_control_enforced_ = resource_enforced;

    if (throttled) {
        health_state_ = DaemonHealthState::HardwareLimited;
    } else if (temp_c > 75.0) {
        health_state_ = DaemonHealthState::ResourceConstrained;
    }
}

void ObservabilityManager::record_log(LogLevel level, std::string_view component, std::string_view message,
                                       std::string_view workload_id, std::string_view model_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    StructuredLogEvent evt;
    evt.timestamp_us = std::chrono::duration_cast<std::chrono::microseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    evt.level = level;
    evt.health_state = health_state_;
    evt.workload_id = workload_id;
    evt.model_id = model_id;
    evt.event_name = std::string(component);
    evt.error_code = std::string(message);
    evt.current_temp_c = current_temp_c_;
    evt.current_power_w = current_power_w_;
    evt.resource_control_enforced = resource_control_enforced_;

    log_history_.push_back(evt);
    if (log_history_.size() > kMaxLogHistory) {
        log_history_.pop_front();
    }
}

DaemonMetricsSnapshot ObservabilityManager::snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    DaemonMetricsSnapshot snap;
    snap.health_state = health_state_;
    snap.workload_count = 1;
    snap.active_workloads = 1;
    snap.total_inferences = total_inferences_;
    snap.total_errors = total_errors_;
    snap.total_cancellations = total_cancellations_;
    snap.total_adaptations = total_adaptations_;
    snap.total_recoveries = total_recoveries_;
    snap.avg_latency_ms = total_inferences_ > 0 ? (total_latency_ms_ / static_cast<double>(total_inferences_)) : 0.0;
    snap.current_cpu_freq_mhz = current_cpu_freq_mhz_;
    snap.current_temp_c = current_temp_c_;
    snap.current_power_w = current_power_w_;
    snap.resource_control_enforced = resource_control_enforced_;
    snap.is_throttled = is_throttled_;
    return snap;
}

bool ObservabilityManager::export_status_json(const std::string& run_dir, const hardware::SystemHardwareInventory& hw_inv,
                                                const std::string& active_model_id, const std::string& state) const {
    std::error_code ec;
    std::filesystem::create_directories(run_dir, ec);
    std::ofstream sf(run_dir + "/status.json", std::ios::trunc);
    if (!sf.is_open()) return false;

    auto snap = snapshot();
    sf << "{\n"
       << "  \"health_state\": \"" << to_string(snap.health_state) << "\",\n"
       << "  \"state\": \"" << state << "\",\n"
       << "  \"active_model_id\": \"" << active_model_id << "\",\n"
       << "  \"cpu_arch\": \"" << hw_inv.cpu.architecture << "\",\n"
       << "  \"cpu_cores\": " << hw_inv.cpu.logical_cores << ",\n"
       << "  \"gpu_detected\": " << (hw_inv.gpu.detected ? "true" : "false") << ",\n"
       << "  \"npu_detected\": " << (hw_inv.npu.detected ? "true" : "false") << ",\n"
       << "  \"total_ram_mb\": " << (hw_inv.memory.total_ram_bytes / (1024 * 1024)) << ",\n"
       << "  \"cgroup_v2_mounted\": " << (hw_inv.kernel.cgroup_v2_mounted ? "true" : "false") << ",\n"
       << "  \"temp_c\": " << measured(snap.current_temp_c) << ",\n"
       << "  \"power_w\": " << measured(snap.current_power_w) << ",\n"
       << "  \"throttled\": " << (snap.is_throttled ? "true" : "false") << ",\n"
       << "  \"resource_control_enforced\": " << (snap.resource_control_enforced ? "true" : "false") << ",\n"
       << "  \"total_inferences\": " << snap.total_inferences << ",\n"
       << "  \"total_errors\": " << snap.total_errors << ",\n"
       << "  \"total_adaptations\": " << snap.total_adaptations << ",\n"
       << "  \"total_recoveries\": " << snap.total_recoveries << ",\n"
       << "  \"avg_latency_ms\": " << snap.avg_latency_ms << "\n"
       << "}\n";
    return sf.good();
}

} // namespace observability
} // namespace arise
