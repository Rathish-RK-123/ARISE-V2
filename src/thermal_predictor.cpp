#include "arise/thermal_predictor.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <numeric>
#include <stdexcept>

namespace arise {

RlsThermalPredictor::RlsThermalPredictor(double forgetting_factor, double initial_covariance, double error_threshold_c)
    : forgetting_factor_(forgetting_factor), initial_covariance_(initial_covariance), error_threshold_c_(error_threshold_c) {
    if (!(forgetting_factor_ >= 0.95 && forgetting_factor_ < 1.0) || !(initial_covariance_ > 0.0) || !(error_threshold_c_ > 0.0)) {
        throw std::invalid_argument("RLS predictor parameters are outside their valid range");
    }
    reset();
}

void RlsThermalPredictor::reset() {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    theta_ = {0.0, 0.0, 0.0};
    for (size_t row = 0; row < covariance_.size(); ++row) {
        for (size_t column = 0; column < covariance_[row].size(); ++column) {
            covariance_[row][column] = row == column ? initial_covariance_ : 0.0;
        }
    }
    have_previous_ = false;
    previous_temperature_c_ = 0.0;
    previous_power_w_ = 0.0;
    observation_count_ = 0;
    recent_prediction_errors_.clear();
}

bool RlsThermalPredictor::update(double temperature_c, double power_w) {
    if (!std::isfinite(temperature_c) || !std::isfinite(power_w)) return false;
    std::unique_lock<std::shared_mutex> lock(mutex_);
    if (have_previous_) {
        const double prediction = predict_locked(previous_temperature_c_, previous_power_w_, 1);
        if (std::isfinite(prediction)) {
            recent_prediction_errors_.push_back(std::abs(temperature_c - prediction));
            if (recent_prediction_errors_.size() > 5) recent_prediction_errors_.pop_front();
        }

        const std::array<double, 3> h{previous_temperature_c_, previous_power_w_, 1.0};
        std::array<double, 3> covariance_h{};
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column) covariance_h[row] += covariance_[row][column] * h[column];
        }
        double denominator = forgetting_factor_;
        for (size_t index = 0; index < 3; ++index) denominator += h[index] * covariance_h[index];
        if (!(denominator > 0.0) || !std::isfinite(denominator)) return false;
        std::array<double, 3> gain{};
        for (size_t index = 0; index < 3; ++index) gain[index] = covariance_h[index] / denominator;
        double predicted_one_step = 0.0;
        for (size_t index = 0; index < 3; ++index) predicted_one_step += h[index] * theta_[index];
        const double residual = temperature_c - predicted_one_step;
        for (size_t index = 0; index < 3; ++index) theta_[index] += gain[index] * residual;

        std::array<double, 3> h_times_covariance{};
        for (size_t column = 0; column < 3; ++column) {
            for (size_t row = 0; row < 3; ++row) h_times_covariance[column] += h[row] * covariance_[row][column];
        }
        std::array<std::array<double, 3>, 3> next_covariance{};
        for (size_t row = 0; row < 3; ++row) {
            for (size_t column = 0; column < 3; ++column) {
                next_covariance[row][column] = (covariance_[row][column] - gain[row] * h_times_covariance[column]) / forgetting_factor_;
            }
        }
        covariance_ = next_covariance;
    }
    previous_temperature_c_ = temperature_c;
    previous_power_w_ = power_w;
    have_previous_ = true;
    ++observation_count_;
    return true;
}

double RlsThermalPredictor::predict_locked(double temperature_c, double power_w, size_t horizon_steps) const {
    double predicted = temperature_c;
    for (size_t step = 0; step < horizon_steps; ++step) {
        predicted = theta_[0] * predicted + theta_[1] * power_w + theta_[2];
    }
    return predicted;
}

double RlsThermalPredictor::predict(double temperature_c, double power_w, size_t horizon_steps) const {
    if (!std::isfinite(temperature_c) || !std::isfinite(power_w)) return std::numeric_limits<double>::quiet_NaN();
    std::shared_lock<std::shared_mutex> lock(mutex_);
    // Before enough observations exist to identify three parameters, use the
    // specification's conservative fallback rather than pretending to know a
    // thermal trajectory.
    if (observation_count_ < 4) return temperature_c + 5.0;
    return predict_locked(temperature_c, power_w, horizon_steps);
}

ThermalModelSnapshot RlsThermalPredictor::snapshot() const {
    std::shared_lock<std::shared_mutex> lock(mutex_);
    const double error_sum = std::accumulate(recent_prediction_errors_.begin(), recent_prediction_errors_.end(), 0.0);
    const double mean_error = recent_prediction_errors_.empty() ? 0.0 : error_sum / static_cast<double>(recent_prediction_errors_.size());
    return {theta_[0], theta_[1], theta_[2], observation_count_, mean_error,
            recent_prediction_errors_.size() == 5 && mean_error > error_threshold_c_};
}

} // namespace arise
