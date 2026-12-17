#pragma once

// Bounded recovery for one ACTIVE workload. Owned and driven by the executor
// thread only, so recoveries of a workload can never overlap.

#include "arise/contract.hpp"
#include "arise/diagnostics/fault_manager.hpp"
#include "arise/diagnostics/recovery_policy.hpp"

#include <chrono>
#include <deque>
#include <functional>
#include <optional>
#include <string>

namespace arise::diagnostics {

// Decides whether a recovery actually worked. Running an action proves nothing:
// it takes consecutive successful inferences and a clean health probe.
class RecoveryVerifier {
public:
    using TimePoint = std::chrono::steady_clock::time_point;
    // Returns why the workload is unhealthy, or nothing when it is fine or
    // the workload offers no probe.
    using Probe = std::function<std::optional<std::string>()>;
    enum class Outcome { Pending, Passed, Failed };

    void begin(int required_successes, TimePoint deadline) {
        remaining_ = required_successes;
        deadline_ = deadline;
        reason_.clear();
    }
    Outcome on_success(TimePoint now, const Probe& probe);
    [[nodiscard]] Outcome check(TimePoint now);
    [[nodiscard]] const std::string& reason() const noexcept { return reason_; }

private:
    int remaining_{0};
    TimePoint deadline_{};
    std::string reason_;
};

struct Directive {
    enum class Kind { Run, Hold, Execute, Unavailable };
    Kind kind{Kind::Run};
    RecoveryAction action{RecoveryAction::Observe};
};

class RecoveryManager {
public:
    using Clock = FaultManager::Clock;
    struct Capabilities {
        bool restart_backend{false};
        bool restart_workload{false};
    };

    RecoveryManager(RecoverySpec spec, FaultManager& faults, std::string workload, Capabilities capabilities,
                    RecoveryVerifier::Probe probe = {},
                    Clock clock = [] { return std::chrono::steady_clock::now(); });

    // `confirmed` skips the consecutive-failure threshold, for conditions the
    // caller has already seen persist.
    void report_failure(FaultCode code, const std::string& subsystem, const std::string& evidence,
                        bool confirmed = false);
    void report_success();
    void set_thermal_critical(bool critical) noexcept { thermal_critical_ = critical; }

    // What the executor should do now. Execute is returned exactly once per action.
    [[nodiscard]] Directive next();
    void action_completed(bool ok, const std::string& detail);

    [[nodiscard]] std::optional<double> rate_limit_hz() const noexcept;
    [[nodiscard]] bool recovering() const noexcept { return phase_ != Phase::Healthy && phase_ != Phase::Unavailable; }
    [[nodiscard]] bool unavailable() const noexcept { return phase_ == Phase::Unavailable; }

private:
    enum class Phase { Healthy, Waiting, Executing, Verifying, Unavailable };
    void plan(FaultCode code);
    void succeed();
    void give_up(const std::string& why);
    [[nodiscard]] long long elapsed_ms() const;

    RecoverySpec spec_;
    FaultManager& faults_;
    std::string workload_;
    Capabilities capabilities_;
    RecoveryVerifier::Probe probe_;
    Clock clock_;
    RecoveryVerifier verifier_;

    Phase phase_{Phase::Healthy};
    FaultCode code_{FaultCode::Unknown};
    RecoveryAction action_{RecoveryAction::Observe};
    RecoveryContext context_;
    int consecutive_failures_{0};
    bool thermal_critical_{false};
    std::chrono::steady_clock::time_point ready_at_{};
    std::chrono::steady_clock::time_point episode_started_{};
    std::deque<std::chrono::steady_clock::time_point> episodes_;
};

} // namespace arise::diagnostics
