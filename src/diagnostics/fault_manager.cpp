#include "arise/diagnostics/fault_manager.hpp"

#include "arise/core/logger.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace arise::diagnostics {
namespace {

std::int64_t epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch()).count();
}

// Evidence can contain plugin-supplied text: keep it bounded and valid JSON.
std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (const unsigned char c : text.substr(0, 300)) {
        if (c == '"' || c == '\\') out += '\\';
        out += c < 0x20 ? ' ' : static_cast<char>(c);
    }
    return out + "\"";
}

const char* describe(const Signal s) {
    switch (s) {
        case Signal::MemoryPressure: return "sustained memory pressure";
        case Signal::CpuPressure: return "sustained CPU pressure";
        case Signal::ThermalAdaptation: return "thermal adaptation active";
        case Signal::SensorFault: return "temperature sensor fault";
        case Signal::AllocationFailure: return "recent allocation failure";
        case Signal::Timeout: return "recent inference timeouts";
        case Signal::ActivationResourceError: return "recent resource acquisition failure";
    }
    return "unknown";
}

struct Rule {
    FaultCode fault;
    std::vector<Signal> signals;
    const char* cause;
};

// Correlation is co-occurrence within the window; it does not prove causation.
const std::vector<Rule>& rules() {
    using C = FaultCode;
    using S = Signal;
    static const std::vector<Rule> table{
        {C::InferenceFailure, {S::MemoryPressure, S::AllocationFailure}, "memory pressure affecting inference"},
        {C::InferenceTimeout, {S::CpuPressure, S::MemoryPressure}, "resource contention delaying inference"},
        {C::InferenceTimeout, {S::ThermalAdaptation}, "thermal degradation slowing inference"},
        {C::BackendFailure, {S::Timeout, S::MemoryPressure}, "backend degradation after repeated delays"},
        {C::ActivationFailure, {S::ActivationResourceError}, "resource acquisition blocked activation"},
    };
    return table;
}

} // namespace

FaultManager::FaultManager(std::shared_ptr<Logger> logger, std::filesystem::path history, Clock clock)
    : logger_(std::move(logger)), history_(std::move(history)), clock_(std::move(clock)) {}

Diagnosis FaultManager::diagnose(const FaultCode code) const {
    const auto now = clock_();
    std::set<Signal> recent;
    for (const auto& [at, what] : signals_) {
        if (now - at <= kCorrelationWindow) recent.insert(what);
    }
    Diagnosis best;
    for (const auto& rule : rules()) {
        if (rule.fault != code) continue;
        std::vector<std::string> supporting;
        for (const auto s : rule.signals) {
            if (recent.count(s) != 0) supporting.emplace_back(describe(s));
        }
        if (supporting.size() > best.supporting.size()) {
            best.probable_cause = rule.cause;
            best.supporting = supporting;
            best.confidence = supporting.size() > 1 ? "medium" : "low";
        }
    }
    return best;
}

Fault FaultManager::raise(const FaultCode code, const std::string& workload, const std::string& subsystem,
                          const std::string& evidence) {
    std::lock_guard lock(mutex_);
    auto& fault = open_[{code, workload}];
    const bool is_new = fault.occurrences == 0;
    if (is_new) {
        fault.id = next_id_++;
        fault.code = code;
        fault.workload = workload;
        fault.subsystem = subsystem;
        fault.first_seen_ms = epoch_ms();
    }
    ++fault.occurrences;
    fault.last_seen_ms = epoch_ms();
    if (fault.evidence.size() < 8 && !evidence.empty() &&
        std::find(fault.evidence.begin(), fault.evidence.end(), evidence) == fault.evidence.end()) {
        fault.evidence.push_back(evidence);
    }
    const auto diagnosis = diagnose(code);
    const bool better = diagnosis.supporting.size() > fault.diagnosis.supporting.size();
    if (is_new || better) fault.diagnosis = diagnosis;
    if (is_new) {
        const auto t = traits(code);
        if (logger_) {
            logger_->log(t.severity == Severity::Warning ? LogLevel::warning : LogLevel::error, "Diagnostics",
                         "Fault #" + std::to_string(fault.id) + " " + t.name + " category=" + to_string(t.category) +
                         " severity=" + to_string(t.severity) + " workload=" + workload + " evidence=" + evidence +
                         " | probable cause: " + diagnosis.probable_cause + " (confidence " + diagnosis.confidence + ")");
        }
        std::ostringstream line;
        line << "\"event\":\"fault_detected\",\"id\":" << fault.id << ",\"fault\":\"" << t.name << "\",\"category\":\""
             << to_string(t.category) << "\",\"severity\":\"" << to_string(t.severity) << "\",\"recoverable\":"
             << (t.recoverable ? "true" : "false") << ",\"workload\":" << quoted(workload) << ",\"subsystem\":"
             << quoted(subsystem) << ",\"evidence\":" << quoted(evidence) << ",\"probable_cause\":"
             << quoted(diagnosis.probable_cause) << ",\"supporting\":[";
        for (std::size_t i = 0; i < diagnosis.supporting.size(); ++i) {
            line << (i ? "," : "") << quoted(diagnosis.supporting[i]);
        }
        line << "],\"confidence\":\"" << diagnosis.confidence << "\"";
        append(line.str());
    }
    return fault;
}

void FaultManager::signal(const Signal what, const std::string& /*detail*/) {
    std::lock_guard lock(mutex_);
    const auto now = clock_();
    signals_.emplace_back(now, what);
    while (!signals_.empty() && (signals_.size() > 256 || now - signals_.front().first > kCorrelationWindow)) {
        signals_.pop_front();
    }
}

void FaultManager::set_resolution(const FaultCode code, const std::string& workload, const Resolution resolution) {
    std::lock_guard lock(mutex_);
    const auto found = open_.find({code, workload});
    if (found == open_.end()) return;
    found->second.resolution = resolution;
    if (resolution == Resolution::Resolved || resolution == Resolution::Unresolved) {
        std::ostringstream line;
        line << "\"event\":\"fault_closed\",\"id\":" << found->second.id << ",\"fault\":\"" << traits(code).name
             << "\",\"resolution\":\"" << to_string(resolution) << "\",\"occurrences\":" << found->second.occurrences;
        append(line.str());
        open_.erase(found);
    }
}

void FaultManager::close_workload(const std::string& workload) {
    std::vector<FaultCode> codes;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [key, fault] : open_) {
            if (key.second == workload) codes.push_back(key.first);
        }
    }
    for (const auto code : codes) set_resolution(code, workload, Resolution::Unresolved);
}

void FaultManager::record_event(const std::string& event, const FaultCode code, const std::string& workload,
                                const std::string& detail, const int attempt, const long long elapsed_ms) {
    std::lock_guard lock(mutex_);
    if (logger_) {
        logger_->log(LogLevel::info, "Recovery", event + " " + traits(code).name + " workload=" + workload +
                     (detail.empty() ? "" : " " + detail) + " attempt=" + std::to_string(attempt));
    }
    std::ostringstream line;
    line << "\"event\":" << quoted(event) << ",\"fault\":\"" << traits(code).name << "\",\"workload\":"
         << quoted(workload) << ",\"detail\":" << quoted(detail) << ",\"attempt\":" << attempt
         << ",\"elapsed_ms\":" << elapsed_ms;
    append(line.str());
}

void FaultManager::record_note(const std::string& event, const std::string& workload, const std::string& detail) {
    std::lock_guard lock(mutex_);
    if (logger_) logger_->log(LogLevel::info, "Predictive", event + " workload=" + workload + " " + detail);
    append("\"event\":" + quoted(event) + ",\"workload\":" + quoted(workload) + ",\"detail\":" + quoted(detail));
}

std::optional<Fault> FaultManager::open_fault(const FaultCode code, const std::string& workload) const {
    std::lock_guard lock(mutex_);
    const auto found = open_.find({code, workload});
    if (found == open_.end()) return std::nullopt;
    return found->second;
}

std::size_t FaultManager::open_count() const {
    std::lock_guard lock(mutex_);
    return open_.size();
}

void FaultManager::append(const std::string& json_fields) {
    if (history_.empty()) return;
    std::error_code ec;
    if (history_.has_parent_path()) std::filesystem::create_directories(history_.parent_path(), ec);
    if (const auto size = std::filesystem::file_size(history_, ec); !ec && size > kMaxHistoryBytes) {
        std::filesystem::rename(history_, history_.string() + ".1", ec);
    }
    std::ofstream out(history_, std::ios::app);
    out << "{\"time_ms\":" << epoch_ms() << "," << json_fields << "}\n";
    if (!out && logger_) logger_->log(LogLevel::error, "Diagnostics", "Cannot write " + history_.string());
}

std::filesystem::path default_history_path() {
    if (const char* env = std::getenv("ARISE_DIAGNOSTICS_PATH")) return env;
    return "/var/lib/arise/diagnostics.jsonl";
}

std::optional<double> PressureMonitor::some_avg10(const std::filesystem::path& file) {
    std::ifstream in(file);
    std::string kind, field;
    if (!(in >> kind >> field) || kind != "some" || field.rfind("avg10=", 0) != 0) return std::nullopt;
    try {
        return std::stod(field.substr(6));
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

void PressureMonitor::track(FaultManager& faults, const std::string& workload, const char* file, const double limit,
                            const FaultCode code, const Signal signal, int& high, int& low) {
    const auto value = some_avg10(root_ / file);
    if (!value) return;
    if (*value >= limit) {
        low = 0;
        if (++high >= kSustainedSamples) {
            faults.signal(signal, file);
            faults.raise(code, workload, "kernel PSI", std::string(file) + " some avg10=" + std::to_string(*value));
        }
    } else {
        high = 0;
        if (++low >= kSustainedSamples) faults.set_resolution(code, workload, Resolution::Resolved);
    }
}

void PressureMonitor::sample(FaultManager& faults, const std::string& workload) {
    track(faults, workload, "memory", kMemorySomeAvg10, FaultCode::MemoryPressure, Signal::MemoryPressure,
          memory_high_, memory_low_);
    track(faults, workload, "cpu", kCpuSomeAvg10, FaultCode::CpuPressure, Signal::CpuPressure, cpu_high_, cpu_low_);
}

} // namespace arise::diagnostics
