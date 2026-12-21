#pragma once
#include "arise/diagnostics/fault_manager.hpp"
#include "arise/predictive/forecast.hpp"
#include "arise/predictive/scheduler.hpp"
#include "arise/predictive/settings.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <sys/types.h>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace arise::predictive {

// One observation. An absent value was not measured; it is never zero.
struct SystemSample {
    double time_s{0.0};
    std::optional<double> cpu_pct;       // whole machine
    std::optional<double> self_cpu_pct;    // this daemon and its plugin worker together
    std::optional<double> worker_cpu_pct;  // the plugin worker alone: the workload (process mode only)
    std::optional<double> mem_available_mb;
    std::optional<double> cpu_freq_mhz;
    std::optional<double> temp_c;
    std::optional<bool> under_voltage;
};

// Reads procfs and sysfs under `root`, so tests can supply their own tree.
class SystemSampler {
public:
    explicit SystemSampler(std::filesystem::path root = "/") : root_(std::move(root)) {}
    // `worker` is a child process whose CPU also counts as our own (-1: none).
    SystemSample read(double time_s, pid_t worker = -1);  // temperature is supplied by the caller

private:
    std::filesystem::path root_;
    std::uint64_t previous_total_{0}, previous_idle_{0};
    std::optional<std::uint64_t> previous_self_;
    std::uint64_t previous_worker_ticks_{0};
    pid_t previous_worker_{-1};
};

enum class Metric : std::size_t { Cpu, Memory, Temperature, Latency, Count };
const char* to_string(Metric metric);

struct Prediction {
    Metric metric{Metric::Cpu};
    double current{0.0};
    double predicted{0.0};
    double limit{0.0};
    bool risk{false};
    std::string confidence;  // "insufficient", "low" or "medium"
    std::string method;      // "trend" or "no_change"
};

struct Status {
    std::vector<Prediction> predictions;
    int level{0};                       // 0 none, 1 half CPU budget, 2 quarter
    std::optional<double> rate_limit_hz;
    std::string reason;
    double mean_latency_ms{0.0};
    double cpu_seconds_per_inference{0.0};
    std::optional<double> rss_mb;
};

// Forecasts resource pressure for one workload and, when allowed, slows it
// before the pressure arrives. Thread safe: the sampler thread decides, the
// executor thread reports inferences and reads the rate limit.
class PredictiveManager {
public:
    static constexpr std::size_t kHistory = 600;

    PredictiveManager(PredictiveSpec spec, std::shared_ptr<diagnostics::FaultManager> faults, std::string workload,
                      std::filesystem::path status_path, unsigned cores,
                      std::function<pid_t()> worker_pid = {});
    ~PredictiveManager();

    void start(std::filesystem::path system_root = "/");
    void stop();

    void observe_inference(double time_s, double latency_ms, double cpu_seconds);
    void set_temperature(std::optional<double> celsius);
    void set_recovering(bool recovering);
    // One decision step; the sampler thread calls it, tests call it directly.
    void tick(SystemSample sample);

    [[nodiscard]] std::optional<double> rate_limit_hz() const;
    [[nodiscard]] Status status() const;
    [[nodiscard]] Score score(Metric metric) const;
    [[nodiscard]] std::size_t history_size() const;

    static double now_s();

private:
    Prediction predict_locked(Metric metric, double current, double now);
    [[nodiscard]] double own_demand_pct_locked() const;
    void write_status_locked() const;

    PredictiveSpec spec_;
    std::shared_ptr<diagnostics::FaultManager> faults_;
    std::string workload_;
    std::filesystem::path status_path_;
    unsigned cores_;
    std::function<pid_t()> worker_pid_;
    // True once our own CPU use is known, so the CPU signal is other load.
    bool external_cpu_{false};
    double self_cpu_pct_{0.0};
    std::optional<double> worker_cpu_pct_;

    mutable std::mutex mutex_;
    std::array<Forecaster, static_cast<std::size_t>(Metric::Count)> forecasters_;
    std::array<ForecastScorer, static_cast<std::size_t>(Metric::Count)> scorers_;
    std::deque<SystemSample> history_;
    std::deque<double> baseline_latencies_;
    double baseline_latency_ms_{0.0};
    double cpu_seconds_{0.0};       // smoothed, per inference
    double latency_ms_{0.0};        // smoothed
    // As measured while not slowed. Budgeting from slowed timings would feed
    // back on itself: slower runs take longer, which would slow them further.
    double free_latency_ms_{0.0};
    double free_cpu_seconds_{0.0};
    std::optional<double> temperature_;
    bool recovering_{false};
    int risk_streak_{0};
    double calm_since_{-1.0};
    double level_changed_{-1.0};
    double pending_outcome_at_{-1.0};
    Metric pending_metric_{Metric::Cpu};
    Status status_;

    std::jthread thread_;
};

}  // namespace arise::predictive
