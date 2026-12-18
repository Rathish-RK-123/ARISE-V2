#pragma once
// Level-and-trend (Holt) forecasting and its own scorecard. Deliberately small:
// no training data, constant memory apart from forecasts awaiting their answer.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <deque>
#include <optional>

namespace arise::predictive {

class Forecaster {
public:
    // Smoothing factors are per second of elapsed time, so irregular sampling
    // does not change how quickly old values are forgotten.
    explicit Forecaster(double level_alpha = 0.3, double trend_beta = 0.1)
        : alpha_(level_alpha), beta_(trend_beta) {}

    void observe(const double time_s, const double value) {
        if (!std::isfinite(value)) return;
        if (count_ == 0) {
            level_ = value;
        } else {
            const double dt = time_s - time_s_;
            if (dt <= 0.0) return;
            const double a = 1.0 - std::pow(1.0 - alpha_, dt);
            const double b = 1.0 - std::pow(1.0 - beta_, dt);
            const double previous = level_;
            level_ = a * value + (1.0 - a) * (level_ + trend_ * dt);
            trend_ = b * (level_ - previous) / dt + (1.0 - b) * trend_;
        }
        time_s_ = time_s;
        ++count_;
    }
    [[nodiscard]] std::optional<double> forecast(const double horizon_s) const {
        if (count_ < 2) return std::nullopt;
        return level_ + trend_ * horizon_s;
    }
    [[nodiscard]] double trend_per_s() const { return trend_; }
    [[nodiscard]] std::size_t count() const { return count_; }
    void reset() { count_ = 0; level_ = trend_ = 0.0; }

private:
    double alpha_, beta_;
    double level_{0.0}, trend_{0.0}, time_s_{0.0};
    std::size_t count_{0};
};

struct Score {
    std::size_t evaluated{0};
    double abs_error{0.0};
    double naive_abs_error{0.0};  // "nothing changes" baseline
    std::size_t true_positive{0}, false_positive{0}, true_negative{0}, false_negative{0};

    [[nodiscard]] double mae() const { return evaluated ? abs_error / static_cast<double>(evaluated) : 0.0; }
    [[nodiscard]] double naive_mae() const { return evaluated ? naive_abs_error / static_cast<double>(evaluated) : 0.0; }
};

// Holds each forecast until its target time, then compares it with reality.
class ForecastScorer {
public:
    // `trend` is what extrapolation says; `predicted` is what was actually issued.
    void expect(const double target_s, const double predicted, const double current, const double trend) {
        if (pending_.size() < kMaxPending) pending_.push_back({target_s, predicted, current, trend});
    }
    // Extrapolation has to keep earning its place against "nothing changes".
    // Until there is evidence either way, it is trusted.
    [[nodiscard]] bool trend_useful() const {
        return score_.evaluated < kWarmup || recent_trend_error_ < recent_naive_error_;
    }
    // `limit` is the risk threshold; `above` says which side of it is risky.
    void settle(const double now_s, const double actual, const double limit, const bool above) {
        const auto risky = [&](const double v) { return above ? v >= limit : v <= limit; };
        while (!pending_.empty() && pending_.front().target_s <= now_s) {
            const auto p = pending_.front();
            pending_.pop_front();
            ++score_.evaluated;
            score_.abs_error += std::abs(p.predicted - actual);
            score_.naive_abs_error += std::abs(p.current - actual);
            recent_trend_error_ = 0.95 * recent_trend_error_ + 0.05 * std::abs(p.trend - actual);
            recent_naive_error_ = 0.95 * recent_naive_error_ + 0.05 * std::abs(p.current - actual);
            if (risky(p.predicted)) ++(risky(actual) ? score_.true_positive : score_.false_positive);
            else ++(risky(actual) ? score_.false_negative : score_.true_negative);
        }
    }
    void discard_pending() { pending_.clear(); }
    [[nodiscard]] const Score& score() const { return score_; }

private:
    static constexpr std::size_t kMaxPending = 512;
    static constexpr std::size_t kWarmup = 10;
    struct Pending { double target_s, predicted, current, trend; };
    double recent_trend_error_{0.0}, recent_naive_error_{0.0};
    std::deque<Pending> pending_;
    Score score_;
};

}  // namespace arise::predictive
