#include "arise/predictive/predictive_manager.hpp"
#include "arise/policy_engine.hpp"
#include "arise/core/process_stats.hpp"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace arise::predictive {
namespace {
std::string number(const double value) {
    std::ostringstream out;
    out.precision(4);
    if (std::isfinite(value)) out << value; else out << "null";
    return out.str();
}
std::string number(const std::optional<double>& value) { return value ? number(*value) : "null"; }

}  // namespace

SystemSample SystemSampler::read(const double time_s, const pid_t worker) {
    SystemSample sample;
    sample.time_s = time_s;

    std::ifstream stat(root_ / "proc/stat");
    std::string cpu;
    std::uint64_t field = 0, total = 0, idle = 0;
    if (stat >> cpu && cpu == "cpu") {
        for (int i = 0; i < 8 && stat >> field; ++i) {
            total += field;
            if (i == 3 || i == 4) idle += field;
        }
        std::optional<std::uint64_t> own = process_cpu_ticks(root_, "self");
        std::uint64_t worker_ticks = 0;
        if (own && worker > 0) {
            worker_ticks = process_cpu_ticks(root_, std::to_string(worker)).value_or(0);
            *own += worker_ticks;
        }
        if (previous_total_ != 0 && total > previous_total_) {
            const auto elapsed = static_cast<double>(total - previous_total_);
            sample.cpu_pct = 100.0 * (1.0 - static_cast<double>(idle - previous_idle_) / elapsed);
            // Unknown for one sample after the worker is replaced.
            if (own && previous_self_ && worker == previous_worker_ && *own >= *previous_self_) {
                sample.self_cpu_pct = std::min(100.0, 100.0 * static_cast<double>(*own - *previous_self_) / elapsed);
                if (worker > 0 && worker_ticks >= previous_worker_ticks_) {
                    sample.worker_cpu_pct = std::min(100.0, 100.0 * static_cast<double>(worker_ticks - previous_worker_ticks_) / elapsed);
                }
            }
        }
        previous_self_ = own;
        previous_worker_ticks_ = worker_ticks;
        previous_worker_ = worker;
        previous_total_ = total;
        previous_idle_ = idle;
    }

    std::ifstream meminfo(root_ / "proc/meminfo");
    for (std::string key; meminfo >> key;) {
        double kib = 0.0;
        if (key == "MemAvailable:" && meminfo >> kib) {
            sample.mem_available_mb = kib / 1024.0;
            break;
        }
        meminfo.ignore(256, '\n');
    }

    if (double khz = 0.0; std::ifstream(root_ / "sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq") >> khz) {
        sample.cpu_freq_mhz = khz / 1000.0;
    }

    // Raspberry Pi firmware exposes its supply monitor as the rpi_volt hwmon.
    std::error_code error;
    for (const auto& entry : std::filesystem::directory_iterator(root_ / "sys/class/hwmon", error)) {
        std::string name;
        std::ifstream(entry.path() / "name") >> name;
        int alarm = 0;
        if (name == "rpi_volt" && std::ifstream(entry.path() / "in0_lcrit_alarm") >> alarm) {
            sample.under_voltage = alarm != 0;
        }
    }
    return sample;
}

const char* to_string(const Metric metric) {
    switch (metric) {
        case Metric::Cpu: return "cpu_pct";
        case Metric::Memory: return "mem_available_mb";
        case Metric::Temperature: return "temp_c";
        case Metric::Latency: return "latency_ms";
        case Metric::Count: break;
    }
    return "unknown";
}

PredictiveManager::PredictiveManager(PredictiveSpec spec, std::shared_ptr<diagnostics::FaultManager> faults,
                                     std::string workload, std::filesystem::path status_path, const unsigned cores,
                                     std::function<pid_t()> worker_pid)
    : spec_(spec), faults_(std::move(faults)), workload_(std::move(workload)),
      status_path_(std::move(status_path)), cores_(std::max(1U, cores)), worker_pid_(std::move(worker_pid)) {}

PredictiveManager::~PredictiveManager() { stop(); }

double PredictiveManager::now_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void PredictiveManager::start(std::filesystem::path system_root) {
    stop();
    thread_ = std::jthread([this, root = std::move(system_root)](const std::stop_token& token) {
        SystemSampler sampler(root);
        std::mutex wait_mutex;
        std::condition_variable_any wake;
        while (!token.stop_requested()) {
            tick(sampler.read(now_s(), worker_pid_ ? worker_pid_() : -1));
            std::unique_lock lock(wait_mutex);
            wake.wait_for(lock, token, std::chrono::milliseconds(spec_.sample_ms), [] { return false; });
        }
    });
}

void PredictiveManager::stop() {
    if (thread_.joinable()) {
        thread_.request_stop();
        thread_.join();
    }
}

void PredictiveManager::observe_inference(const double time_s, const double latency_ms, const double cpu_seconds) {
    std::lock_guard lock(mutex_);
    latency_ms_ = latency_ms_ == 0.0 ? latency_ms : 0.8 * latency_ms_ + 0.2 * latency_ms;
    if (cpu_seconds > 0.0) cpu_seconds_ = cpu_seconds_ == 0.0 ? cpu_seconds : 0.8 * cpu_seconds_ + 0.2 * cpu_seconds;
    if (status_.level == 0) {
        free_latency_ms_ = latency_ms_;
        free_cpu_seconds_ = cpu_seconds_;
    }
    // The workload's own early behaviour defines "degraded" for it.
    if (baseline_latency_ms_ == 0.0) {
        baseline_latencies_.push_back(latency_ms);
        if (baseline_latencies_.size() >= static_cast<std::size_t>(spec_.min_samples)) {
            auto sorted = baseline_latencies_;
            std::sort(sorted.begin(), sorted.end());
            baseline_latency_ms_ = sorted[sorted.size() / 2];
        }
    }
    const auto index = static_cast<std::size_t>(Metric::Latency);
    if (baseline_latency_ms_ > 0.0) {
        scorers_[index].settle(time_s, latency_ms, baseline_latency_ms_ * spec_.latency_factor, true);
    }
    forecasters_[index].observe(time_s, latency_ms);
}

void PredictiveManager::set_temperature(const std::optional<double> celsius) {
    std::lock_guard lock(mutex_);
    temperature_ = celsius;
}

void PredictiveManager::set_recovering(const bool recovering) {
    std::lock_guard lock(mutex_);
    recovering_ = recovering;
}

Prediction PredictiveManager::predict_locked(const Metric metric, const double current, const double now) {
    const auto index = static_cast<std::size_t>(metric);
    auto& forecaster = forecasters_[index];
    Prediction p;
    p.metric = metric;
    p.current = current;
    const bool above = metric != Metric::Memory;
    switch (metric) {
        case Metric::Cpu: p.limit = external_cpu_ ? spec_.cpu_external_pct : spec_.cpu_high_pct; break;
        case Metric::Memory: p.limit = spec_.mem_available_min_mb; break;
        case Metric::Temperature: p.limit = spec_.temp_high_c; break;
        default: p.limit = baseline_latency_ms_ * spec_.latency_factor; break;
    }
    const auto horizon = static_cast<double>(spec_.horizon_s);
    const auto forecast = forecaster.forecast(horizon);
    double trend = forecast.value_or(current);
    trend = metric == Metric::Cpu ? std::clamp(trend, 0.0, 100.0)
          : metric == Metric::Temperature ? trend : std::max(0.0, trend);
    const bool extrapolate = scorers_[index].trend_useful();
    p.method = extrapolate ? "trend" : "no_change";
    p.predicted = extrapolate ? trend : current;
    const bool enough = forecast && forecaster.count() >= static_cast<std::size_t>(spec_.min_samples) && p.limit > 0.0;
    const auto& score = scorers_[index].score();
    // "medium" must be earned: checked forecasts that beat the naive baseline.
    p.confidence = !enough ? "insufficient"
        : (extrapolate && score.evaluated >= 30 && score.mae() < score.naive_mae()) ? "medium" : "low";
    p.risk = enough && (above ? p.predicted >= p.limit : p.predicted <= p.limit);
    // Other load matters only if together with our own demand it fills the machine.
    if (metric == Metric::Cpu && external_cpu_) p.risk = p.risk && p.predicted + own_demand_pct_locked() >= spec_.cpu_high_pct;
    if (enough) scorers_[index].expect(now + horizon, p.predicted, current, trend);
    return p;
}

// What the workload uses when nothing restricts it, from level-0 timings, so
// that slowing down does not itself make the pressure look gone.
double PredictiveManager::own_demand_pct_locked() const {
    double demand = self_cpu_pct_;
    if (free_latency_ms_ > 0.0 && free_cpu_seconds_ > 0.0) {
        demand = std::max(demand, 100.0 * free_cpu_seconds_ / (free_latency_ms_ / 1000.0) / static_cast<double>(cores_));
    }
    return std::min(demand, 100.0);
}

void PredictiveManager::tick(SystemSample sample) {
    std::lock_guard lock(mutex_);
    if (!sample.temp_c) sample.temp_c = temperature_;
    const double now = sample.time_s;
    history_.push_back(sample);
    while (history_.size() > kHistory) history_.pop_front();

    if (sample.under_voltage && faults_) {
        using diagnostics::FaultCode;
        if (*sample.under_voltage) {
            faults_->raise(FaultCode::UnderVoltage, workload_, "power supply", "firmware under-voltage alarm");
        } else {
            faults_->set_resolution(FaultCode::UnderVoltage, workload_, diagnostics::Resolution::Resolved);
        }
    }

    status_.predictions.clear();
    std::optional<double> cpu = sample.cpu_pct;
    if (cpu && sample.self_cpu_pct) {
        if (!external_cpu_) {  // the signal changes meaning: start it afresh
            external_cpu_ = true;
            forecasters_[static_cast<std::size_t>(Metric::Cpu)] = {};
            scorers_[static_cast<std::size_t>(Metric::Cpu)] = {};
        }
        self_cpu_pct_ = *sample.self_cpu_pct;
        worker_cpu_pct_ = sample.worker_cpu_pct;
        cpu = std::clamp(*cpu - *sample.self_cpu_pct, 0.0, 100.0);
    } else if (external_cpu_) {
        cpu.reset();  // unknown share this time; do not mix the two signals
    }
    const std::array<std::pair<Metric, std::optional<double>>, 3> measured{{
        {Metric::Cpu, cpu}, {Metric::Memory, sample.mem_available_mb}, {Metric::Temperature, sample.temp_c}}};
    for (const auto& [metric, value] : measured) {
        if (!value) continue;
        const auto index = static_cast<std::size_t>(metric);
        const bool other_load = metric == Metric::Cpu && external_cpu_;
        const double limit = metric == Metric::Cpu ? (external_cpu_ ? spec_.cpu_external_pct : spec_.cpu_high_pct)
            : metric == Metric::Memory ? spec_.mem_available_min_mb : spec_.temp_high_c;
        // Forecasts made before an intervention no longer test the forecaster.
        // Our slowdown does not change what other processes do.
        if (status_.level == 0 || other_load) scorers_[index].settle(now, *value, limit, metric != Metric::Memory);
        forecasters_[index].observe(now, *value);
        status_.predictions.push_back(predict_locked(metric, *value, now));
    }
    if (const auto& latency = forecasters_[static_cast<std::size_t>(Metric::Latency)];
        latency.count() > 0 && baseline_latency_ms_ > 0.0) {
        status_.predictions.push_back(predict_locked(Metric::Latency, latency_ms_, now));
    }

    // What happened after the forecast that last triggered an action?
    if (pending_outcome_at_ >= 0.0 && now >= pending_outcome_at_) {
        for (const auto& p : status_.predictions) {
            if (p.metric != pending_metric_) continue;
            const bool happened = p.metric == Metric::Memory ? p.current <= p.limit : p.current >= p.limit;
            if (faults_) {
                faults_->record_note("prediction_outcome", workload_,
                                     std::string(to_string(p.metric)) + " actual=" + number(p.current) +
                                     " limit=" + number(p.limit) + (happened ? " pressure_observed" : " pressure_not_observed"));
            }
        }
        pending_outcome_at_ = -1.0;
    }

    const auto risky = std::find_if(status_.predictions.begin(), status_.predictions.end(),
                                    [](const Prediction& p) { return p.risk; });
    const bool risk = risky != status_.predictions.end();
    risk_streak_ = risk ? risk_streak_ + 1 : 0;
    if (risk) calm_since_ = -1.0;
    else if (calm_since_ < 0.0) calm_since_ = now;

    ProactiveContext context;
    context.level = status_.level;
    context.sustained_risk = risk_streak_ >= spec_.consecutive;
    context.calm_for_s = calm_since_ < 0.0 ? 0.0 : now - calm_since_;
    context.since_change_s = level_changed_ < 0.0 ? 1e9 : now - level_changed_;
    context.recovering = recovering_;
    context.critical = spec_.critical;
    context.adapt_allowed = spec_.adapt;
    const auto decision = PolicyEngine::select_proactive(context, spec_);
    status_.reason = decision.reason;

    if (decision.level != status_.level) {
        const bool raised = decision.level > status_.level;
        status_.level = decision.level;
        level_changed_ = now;
        risk_streak_ = 0;
        // Intervention changes what later samples mean.
        for (std::size_t i = 0; i < scorers_.size(); ++i) {
            if (!(external_cpu_ && i == static_cast<std::size_t>(Metric::Cpu))) scorers_[i].discard_pending();
        }
        if (faults_) {
            std::string note = "level=" + std::to_string(decision.level) + " reason=" + decision.reason;
            if (risk) {
                note += std::string(" ") + to_string(risky->metric) + "=" + number(risky->current) +
                        " predicted=" + number(risky->predicted) + " limit=" + number(risky->limit) +
                        " confidence=" + risky->confidence;
            }
            faults_->record_note(raised ? "proactive_slowdown" : "proactive_relax", workload_, note);
        }
        if (raised && risk) {
            pending_outcome_at_ = now + spec_.horizon_s;
            pending_metric_ = risky->metric;
        }
    }

    status_.mean_latency_ms = latency_ms_;
    status_.cpu_seconds_per_inference = cpu_seconds_;
    status_.rss_mb = process_rss_mb("self");
    if (const pid_t worker = worker_pid_ ? worker_pid_() : -1; worker > 0 && status_.rss_mb) {
        *status_.rss_mb += process_rss_mb(std::to_string(worker)).value_or(0.0);
    }
    status_.rate_limit_hz.reset();
    if (status_.level > 0 && free_latency_ms_ > 0.0) {
        const double run_time_s = free_latency_ms_ / 1000.0;
        const double per_inference = free_cpu_seconds_ > 0.0 ? free_cpu_seconds_ : run_time_s;
        // Unrestricted, the workload runs back to back; budget a share of that.
        const double unrestricted_hz = 1.0 / std::max(run_time_s, 0.2);
        const double used_cores = std::min(static_cast<double>(cores_), per_inference * unrestricted_hz);
        const double share = status_.level == 1 ? 0.5 : 0.25;
        const auto plan = plan_rates({{workload_, 5, spec_.critical, per_inference, unrestricted_hz, spec_.min_rate_hz}},
                                     used_cores * share);
        status_.rate_limit_hz = plan.front().rate_hz;
    }
    write_status_locked();
}

void PredictiveManager::write_status_locked() const {
    if (status_path_.empty()) return;
    const auto temporary = status_path_.string() + ".tmp";
    {
        std::ofstream out(temporary, std::ios::trunc);
        if (!out) return;
        out << "{\n  \"mode\": \"" << (spec_.adapt ? "adapt" : "observe") << "\",\n"
            << "  \"horizon_s\": " << spec_.horizon_s << ",\n"
            << "  \"level\": " << status_.level << ",\n"
            << "  \"reason\": \"" << status_.reason << "\",\n"
            << "  \"rate_limit_hz\": " << number(status_.rate_limit_hz) << ",\n"
            << "  \"mean_latency_ms\": " << number(status_.mean_latency_ms) << ",\n"
            << "  \"cpu_seconds_per_inference\": " << number(status_.cpu_seconds_per_inference) << ",\n"
            << "  \"rss_mb\": " << number(status_.rss_mb) << ",\n"
            << "  \"cpu_signal\": \"" << (external_cpu_ ? "external" : "total") << "\",\n"
            << "  \"self_cpu_pct\": " << (external_cpu_ ? number(self_cpu_pct_) : "null") << ",\n"
            << "  \"workload_cpu_pct\": " << (external_cpu_ ? number(worker_cpu_pct_) : "null") << ",\n"
            << "  \"overhead_cpu_pct\": "
            << (external_cpu_ && worker_cpu_pct_ ? number(std::max(0.0, self_cpu_pct_ - *worker_cpu_pct_)) : "null") << ",\n"
            << "  \"under_voltage\": "
            << (history_.empty() || !history_.back().under_voltage ? "null" : *history_.back().under_voltage ? "true" : "false")
            << ",\n  \"predictions\": [";
        bool first = true;
        for (const auto& p : status_.predictions) {
            const auto& s = scorers_[static_cast<std::size_t>(p.metric)].score();
            out << (first ? "\n" : ",\n") << "    {\"metric\": \"" << to_string(p.metric)
                << "\", \"current\": " << number(p.current) << ", \"predicted\": " << number(p.predicted)
                << ", \"limit\": " << number(p.limit) << ", \"risk\": " << (p.risk ? "true" : "false")
                << ", \"method\": \"" << p.method << "\", \"confidence\": \"" << p.confidence << "\", \"evaluated\": " << s.evaluated
                << ", \"mae\": " << number(s.mae()) << ", \"naive_mae\": " << number(s.naive_mae())
                << ", \"tp\": " << s.true_positive << ", \"fp\": " << s.false_positive
                << ", \"tn\": " << s.true_negative << ", \"fn\": " << s.false_negative << "}";
            first = false;
        }
        out << "\n  ]\n}\n";
    }
    std::error_code error;
    std::filesystem::rename(temporary, status_path_, error);
}

std::optional<double> PredictiveManager::rate_limit_hz() const {
    std::lock_guard lock(mutex_);
    return status_.rate_limit_hz;
}
Status PredictiveManager::status() const {
    std::lock_guard lock(mutex_);
    return status_;
}
Score PredictiveManager::score(const Metric metric) const {
    std::lock_guard lock(mutex_);
    return scorers_[static_cast<std::size_t>(metric)].score();
}
std::size_t PredictiveManager::history_size() const {
    std::lock_guard lock(mutex_);
    return history_.size();
}

}  // namespace arise::predictive
