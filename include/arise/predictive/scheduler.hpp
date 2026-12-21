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

// Critical workloads are served first and never reduced. The rest are served
// by priority, highest first (a higher priority is always satisfied before a
// lower one), but never drop below their minimum rate, so the budget can be
// exceeded when the minimums alone do not fit. Workloads of EQUAL priority
// split what their priority level receives max-min fairly in CPU terms: nobody
// gets more than it asked for and no one is favoured by its position in the
// list. (The previous rule let the first of several equals take everything.)
inline std::vector<Allocation> plan_rates(const std::vector<WorkloadDemand>& demands, double budget_cores) {
    std::vector<std::size_t> order(demands.size());
    std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](const std::size_t a, const std::size_t b) {
        if (demands[a].critical != demands[b].critical) return demands[a].critical;
        return demands[a].priority > demands[b].priority;
    });
    std::vector<Allocation> result(demands.size());
    const auto finish = [&](const std::size_t i, const double rate) {
        budget_cores -= rate * demands[i].cpu_seconds_per_inference;
        result[i] = {demands[i].id, rate, rate < demands[i].desired_hz};
    };
    for (std::size_t at = 0; at < order.size();) {
        const auto& first = demands[order[at]];
        std::size_t end = at + 1;
        while (end < order.size() && demands[order[end]].critical == first.critical &&
               demands[order[end]].priority == first.priority) ++end;
        if (first.critical) {
            for (std::size_t k = at; k < end; ++k) finish(order[k], demands[order[k]].desired_hz);
            at = end;
            continue;
        }
        // Water-filling over the level: members whose whole demand fits under
        // the equal share are satisfied and their surplus is shared again.
        std::vector<std::size_t> open(order.begin() + static_cast<std::ptrdiff_t>(at),
                                      order.begin() + static_cast<std::ptrdiff_t>(end));
        double pool = std::max(0.0, budget_cores);
        std::vector<double> granted(demands.size(), -1.0);  // cores; -1 = not settled
        for (bool changed = true; changed && !open.empty();) {
            changed = false;
            const double share = pool / static_cast<double>(open.size());
            for (auto it = open.begin(); it != open.end();) {
                const auto& d = demands[*it];
                const double want = d.desired_hz * d.cpu_seconds_per_inference;
                if (d.cpu_seconds_per_inference <= 0.0 || want <= share) {
                    granted[*it] = want;
                    pool -= want;
                    it = open.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }
        for (const auto i : open) granted[i] = pool / static_cast<double>(open.size());
        for (std::size_t k = at; k < end; ++k) {
            const auto i = order[k];
            const auto& d = demands[i];
            double rate = d.desired_hz;
            if (d.cpu_seconds_per_inference > 0.0) {
                rate = std::min(d.desired_hz, std::max(granted[i] / d.cpu_seconds_per_inference, d.min_hz));
            }
            finish(i, rate);
        }
        at = end;
    }
    return result;
}

}  // namespace arise::predictive
