#pragma once
// Divides a CPU budget between workloads. Pure, so it is deterministic.
#include <algorithm>
#include <numeric>
#include <string>
#include <vector>

namespace arise::predictive {

struct WorkloadDemand {
    std::string id;
    int priority{5};  // 1 (lowest) to 10
    bool critical{false};
    double cpu_seconds_per_inference{0.0};
    double desired_hz{0.0};
    double min_hz{0.0};
};

struct Allocation {
    std::string id;
    double rate_hz{0.0};
    bool reduced{false};
};

// Critical workloads are served first and never reduced. The rest share what
// is left in priority order, but never drop below their minimum rate, so the
// budget can be exceeded when the minimums alone do not fit.
inline std::vector<Allocation> plan_rates(const std::vector<WorkloadDemand>& demands, double budget_cores) {
    std::vector<std::size_t> order(demands.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) {
        if (demands[a].critical != demands[b].critical) return demands[a].critical;
        return demands[a].priority > demands[b].priority;
    });
    std::vector<Allocation> result(demands.size());
    for (const auto i : order) {
        const auto& d = demands[i];
        double rate = d.desired_hz;
        if (!d.critical && d.cpu_seconds_per_inference > 0.0) {
            const double affordable = std::max(0.0, budget_cores) / d.cpu_seconds_per_inference;
            rate = std::min(d.desired_hz, std::max(affordable, d.min_hz));
        }
        budget_cores -= rate * d.cpu_seconds_per_inference;
        result[i] = {d.id, rate, rate < d.desired_hz};
    }
    return result;
}

}  // namespace arise::predictive
