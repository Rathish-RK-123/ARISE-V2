#pragma once

#include <atomic>
#include <string_view>

namespace arise {

// A workload is deliberately inert until the owner explicitly activates it.
// ARMED means the declarative contract and its plugin have been validated;
// ACTIVE grants the implementation permission to acquire devices, load model
// weights, calibrate, and begin inference.
enum class WorkloadLifecycleState : unsigned char {
    Unloaded,
    Armed,
    Active,
};

[[nodiscard]] constexpr std::string_view to_string(const WorkloadLifecycleState state) noexcept {
    switch (state) {
        case WorkloadLifecycleState::Unloaded: return "UNLOADED";
        case WorkloadLifecycleState::Armed: return "ARMED";
        case WorkloadLifecycleState::Active: return "ACTIVE";
    }
    return "UNKNOWN";
}

class WorkloadLifecycle final {
public:
    [[nodiscard]] WorkloadLifecycleState state() const noexcept {
        return state_.load(std::memory_order_acquire);
    }

    // The caller has completed passive validation only: no backend handles,
    // model weights, inference requests, or hardware devices may be acquired.
    [[nodiscard]] bool arm() noexcept {
        auto expected = WorkloadLifecycleState::Unloaded;
        return state_.compare_exchange_strong(expected, WorkloadLifecycleState::Armed,
                                              std::memory_order_acq_rel);
    }

    // The caller has completed an explicit activation request and may now
    // create active resources. A failed activation must leave the state ARMED.
    [[nodiscard]] bool activate() noexcept {
        auto expected = WorkloadLifecycleState::Armed;
        return state_.compare_exchange_strong(expected, WorkloadLifecycleState::Active,
                                              std::memory_order_acq_rel);
    }

    // ACTIVE resources have been stopped and released. The validated
    // contract/plugin remain available for a later explicit reactivation.
    [[nodiscard]] bool deactivate() noexcept {
        auto expected = WorkloadLifecycleState::Active;
        return state_.compare_exchange_strong(expected, WorkloadLifecycleState::Armed,
                                              std::memory_order_acq_rel);
    }

    void reset() noexcept { state_.store(WorkloadLifecycleState::Unloaded, std::memory_order_release); }

private:
    std::atomic<WorkloadLifecycleState> state_{WorkloadLifecycleState::Unloaded};
};

} // namespace arise
