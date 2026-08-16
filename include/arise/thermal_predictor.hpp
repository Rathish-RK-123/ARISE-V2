#pragma once

#include <array>
#include <cstddef>
#include <deque>
#include <shared_mutex>

namespace arise {

struct ThermalModelSnapshot {
    double a{0.0};
    double b{0.0};
    double c{0.0};
    size_t observation_count{0};
    double mean_prediction_error_c{0.0};
    bool recalibration_needed{false};
};

// Online first-order RC thermal model fitted with three-parameter recursive
// least squares. It is independent of any workload/backend and uses only
// observed temperature and power pairs.
class RlsThermalPredictor final {
public:
    explicit RlsThermalPredictor(double forgetting_factor = 0.99, double initial_covariance = 1000.0,
                                 double error_threshold_c = 3.0);

    // Records a real telemetry observation. Invalid/non-finite readings are
    // rejected so a sensor fault cannot silently corrupt the predictor.
    bool update(double temperature_c, double power_w);
    [[nodiscard]] double predict(double temperature_c, double power_w, size_t horizon_steps) const;
    [[nodiscard]] ThermalModelSnapshot snapshot() const;
    void reset();

private:
    [[nodiscard]] double predict_locked(double temperature_c, double power_w, size_t horizon_steps) const;

    const double forgetting_factor_;
    const double initial_covariance_;
    const double error_threshold_c_;
    mutable std::shared_mutex mutex_;
    std::array<double, 3> theta_{0.0, 0.0, 0.0};
    std::array<std::array<double, 3>, 3> covariance_{};
    bool have_previous_{false};
    double previous_temperature_c_{0.0};
    double previous_power_w_{0.0};
    size_t observation_count_{0};
    std::deque<double> recent_prediction_errors_;
};

} // namespace arise
