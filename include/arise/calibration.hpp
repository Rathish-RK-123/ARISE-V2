#pragma once

#include "arise/contract.hpp"
#include "arise/daemon.hpp"
#include "arise/phase1.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace arise {

// Measured performance profile for a single model variant
struct ModelProfile {
    std::string model_id;
    double fps;
    double latency_p50_ms;
    double latency_p95_ms;
    double latency_p99_ms;
    double power_w_mean;
    double power_w_p95;
    double switch_latency_us;
};

// Fitted RC thermal model parameters: T(k+1) = a*T(k) + b*P(k) + c
struct RCParams {
    double a;
    double b;
    double c;
};

// Calibration validation result for a single model
struct CalibrationViolation {
    std::string model_id;
    std::vector<std::string> violations;
};

// Injectable interfaces for hardware-specific operations.
// Production: real inference engine + sensors. Tests: mocks.
using InferenceFn = std::function<double()>;  // Returns latency in ms
using PowerReadFn = std::function<double()>;  // Returns power in watts
using TempReadFn = std::function<double()>;   // Returns temp in Celsius
using SwitchFn = std::function<double()>;     // Returns switch latency in us
using StressLoadFn = std::function<void(bool start)>;  // Start/stop CPU stress

class CalibrationModule {
public:
    CalibrationModule(const QoSContract& contract,
                      std::shared_ptr<Logger> logger,
                      std::shared_ptr<EventBus<DaemonEvent>> daemon_bus = nullptr);
    ~CalibrationModule();

    // Set hardware interface callbacks (must be called before calibrate())
    void set_inference_fn(const std::string& model_id, InferenceFn fn);
    void set_power_reader(PowerReadFn fn);
    void set_temp_reader(TempReadFn fn);
    void set_switch_fn(const std::string& model_id, SwitchFn fn);
    void set_stress_load_fn(StressLoadFn fn);

    // Run full calibration: measure all models + fit RC params
    // Executes asynchronously.
    void calibrate();

    // Block until calibration completes (used for testing)
    void wait_for_calibration() const;
    // Returns true once calibration has finished, waiting at most `timeout`.
    [[nodiscard]] bool wait_for_calibration_for(std::chrono::milliseconds timeout) const;
    // Stops a running calibration after the current inference or sample.
    void cancel();
    [[nodiscard]] bool cancelled() const noexcept { return cancel_requested_.load(); }

    // Validate measured profiles against contract constraints
    std::vector<CalibrationViolation> validate_against_contract() const;

    // Apply contract_infeasible_policy if needed
    void apply_infeasible_policy();

    // Persist results to SQLite
    void persist_to_sqlite(const std::string& db_path) const;

    // Accessors
    [[nodiscard]] const std::vector<ModelProfile>& profiles() const { return profiles_; }
    [[nodiscard]] const RCParams& rc_params() const { return rc_params_; }

private:
    void calibrate_model(const ModelSpec& model);
    void calibrate_thermal_model();
    RCParams fit_rc_params(const std::vector<double>& temps,
                           const std::vector<double>& powers,
                           double dt) const;

    const QoSContract& contract_;
    std::shared_ptr<Logger> logger_;
    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;

    std::map<std::string, InferenceFn> inference_fns_;
    std::map<std::string, SwitchFn> switch_fns_;
    PowerReadFn power_reader_;
    TempReadFn temp_reader_;
    StressLoadFn stress_load_fn_;

    std::vector<ModelProfile> profiles_;
    RCParams rc_params_{0.0, 0.0, 0.0};

    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    bool is_done_{false};
    std::atomic<bool> cancel_requested_{false};

    std::jthread calibration_thread_;
};

} // namespace arise
