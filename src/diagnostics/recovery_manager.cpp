#include "arise/diagnostics/recovery_manager.hpp"

#include "arise/policy_engine.hpp"

#include <algorithm>

namespace arise::diagnostics {

RecoveryVerifier::Outcome RecoveryVerifier::on_success(const TimePoint now, const Probe& probe) {
    if (const auto outcome = check(now); outcome == Outcome::Failed) return outcome;
    if (--remaining_ > 0) return Outcome::Pending;
    if (probe) {
        if (const auto unhealthy = probe()) {
            reason_ = *unhealthy;
            return Outcome::Failed;
        }
    }
    return Outcome::Passed;
}

RecoveryVerifier::Outcome RecoveryVerifier::check(const TimePoint now) {
    if (now <= deadline_) return Outcome::Pending;
    reason_ = "not enough successful inferences before the verification deadline";
    return Outcome::Failed;
}

RecoveryManager::RecoveryManager(RecoverySpec spec, FaultManager& faults, std::string workload,
                                 Capabilities capabilities, RecoveryVerifier::Probe probe, Clock clock)
    : spec_(spec), faults_(faults), workload_(std::move(workload)), capabilities_(capabilities),
      probe_(std::move(probe)), clock_(std::move(clock)) {}

long long RecoveryManager::elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clock_() - episode_started_).count();
}

void RecoveryManager::report_failure(const FaultCode code, const std::string& subsystem, const std::string& evidence,
                                     const bool confirmed) {
    if (phase_ == Phase::Unavailable) return;
    faults_.raise(code, workload_, subsystem, evidence);
    if (code == FaultCode::AllocationFailure) faults_.signal(Signal::AllocationFailure, evidence);
    if (code == FaultCode::InferenceTimeout) faults_.signal(Signal::Timeout, evidence);

    const auto t = traits(code);
    if (t.severity == Severity::Critical && !t.recoverable) {
        code_ = code;
        episode_started_ = clock_();
        give_up("fault is not recoverable in process");
        return;
    }
    if (!t.recoverable) return;

    if (phase_ == Phase::Healthy) {
        // A single bad inference is recorded, not acted on.
        if (!confirmed && ++consecutive_failures_ < spec_.failure_threshold) return;
        const auto now = clock_();
        episodes_.push_back(now);
        while (now - episodes_.front() > std::chrono::seconds(spec_.episode_window_s)) episodes_.pop_front();
        context_ = {};
        context_.episodes = static_cast<int>(episodes_.size());
        episode_started_ = now;
        plan(code);
    } else if (phase_ == Phase::Verifying) {
        faults_.record_event("verification_failed", code_, workload_, evidence,
                             context_.backend_restarts + context_.workload_restarts, elapsed_ms());
        plan(code);
    }
}

void RecoveryManager::plan(const FaultCode code) {
    if (code != code_) faults_.set_resolution(code_, workload_, Resolution::Unresolved);
    code_ = code;
    context_.code = code;
    context_.can_restart_backend = capabilities_.restart_backend;
    context_.can_restart_workload = capabilities_.restart_workload;
    context_.thermal_critical = thermal_critical_;
    action_ = PolicyEngine::select_recovery(context_, spec_);
    if (action_ == RecoveryAction::Degrade) {
        give_up("recovery options exhausted");
        return;
    }
    faults_.set_resolution(code_, workload_, Resolution::Recovering);
    const int restarts = context_.backend_restarts + context_.workload_restarts;
    auto delay = std::chrono::milliseconds(0);
    if (action_ == RecoveryAction::Defer) {
        delay = std::chrono::milliseconds(spec_.backoff_max_ms);
    } else if (action_ != RecoveryAction::Adapt) {
        const long long scaled = static_cast<long long>(spec_.backoff_initial_ms) << std::min(restarts, 10);
        delay = std::chrono::milliseconds(std::min<long long>(scaled, spec_.backoff_max_ms));
    }
    ready_at_ = clock_() + delay;
    phase_ = Phase::Waiting;
    faults_.record_event("recovery_planned", code_, workload_,
                         std::string(to_string(action_)) + " after " + std::to_string(delay.count()) + " ms",
                         restarts + 1, elapsed_ms());
}

Directive RecoveryManager::next() {
    using Kind = Directive::Kind;
    switch (phase_) {
        case Phase::Healthy: return {Kind::Run, RecoveryAction::Observe};
        case Phase::Unavailable: return {Kind::Unavailable, RecoveryAction::Degrade};
        case Phase::Executing: return {Kind::Hold, action_};
        case Phase::Verifying:
            if (verifier_.check(clock_()) == RecoveryVerifier::Outcome::Failed) {
                faults_.record_event("verification_failed", code_, workload_, verifier_.reason(), 0, elapsed_ms());
                plan(code_);
                return next();
            }
            return {Kind::Run, action_};
        case Phase::Waiting: break;
    }
    if (clock_() < ready_at_) return {Kind::Hold, action_};
    if (action_ == RecoveryAction::Defer) {
        context_.thermal_critical = thermal_critical_;
        plan(code_);
        return {Kind::Hold, action_};
    }
    switch (action_) {
        case RecoveryAction::Adapt: ++context_.adaptations; break;
        case RecoveryAction::RestartBackend: ++context_.backend_restarts; break;
        case RecoveryAction::RestartWorkload: ++context_.workload_restarts; break;
        default: break;
    }
    faults_.record_event("recovery_started", code_, workload_, to_string(action_),
                         context_.backend_restarts + context_.workload_restarts, elapsed_ms());
    phase_ = Phase::Executing;
    return {Kind::Execute, action_};
}

void RecoveryManager::action_completed(const bool ok, const std::string& detail) {
    if (phase_ != Phase::Executing) return;
    faults_.record_event(ok ? "recovery_action_completed" : "recovery_action_failed", code_, workload_,
                         std::string(to_string(action_)) + (detail.empty() ? "" : ": " + detail), 0, elapsed_ms());
    if (!ok) {
        plan(code_);
        return;
    }
    verifier_.begin(spec_.verify_successes, clock_() + std::chrono::seconds(spec_.verify_timeout_s));
    phase_ = Phase::Verifying;
}

void RecoveryManager::report_success() {
    consecutive_failures_ = 0;
    if (phase_ == Phase::Healthy) {
        // Isolated failures that never reached the threshold are closed here.
        for (const auto code : {FaultCode::InferenceFailure, FaultCode::InferenceTimeout, FaultCode::BackendFailure,
                                FaultCode::InputUnavailable, FaultCode::PluginExecution, FaultCode::AllocationFailure}) {
            faults_.set_resolution(code, workload_, Resolution::Resolved);
        }
        return;
    }
    if (phase_ != Phase::Verifying) return;
    switch (verifier_.on_success(clock_(), probe_)) {
        case RecoveryVerifier::Outcome::Passed: succeed(); break;
        case RecoveryVerifier::Outcome::Failed:
            faults_.record_event("verification_failed", code_, workload_, verifier_.reason(), 0, elapsed_ms());
            faults_.raise(FaultCode::PluginHealth, workload_, "health probe", verifier_.reason());
            plan(code_);
            break;
        case RecoveryVerifier::Outcome::Pending: break;
    }
}

void RecoveryManager::succeed() {
    faults_.record_event("recovery_verified", code_, workload_, to_string(action_),
                         context_.backend_restarts + context_.workload_restarts, elapsed_ms());
    faults_.set_resolution(code_, workload_, Resolution::Resolved);
    faults_.set_resolution(FaultCode::PluginHealth, workload_, Resolution::Resolved);
    phase_ = Phase::Healthy;
}

void RecoveryManager::give_up(const std::string& why) {
    phase_ = Phase::Unavailable;
    faults_.record_event("recovery_abandoned", code_, workload_, why,
                         context_.backend_restarts + context_.workload_restarts, elapsed_ms());
    faults_.set_resolution(code_, workload_, Resolution::Unresolved);
}

std::optional<double> RecoveryManager::rate_limit_hz() const noexcept {
    if (phase_ == Phase::Healthy) return std::nullopt;
    return 1.0;
}

} // namespace arise::diagnostics
