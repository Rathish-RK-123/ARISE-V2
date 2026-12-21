#pragma once
namespace arise::predictive {

// Contract `arise_contract.predictive`. Off unless asked for; `adapt` is a
// second opt-in because it changes how often the workload runs.
struct PredictiveSpec {
    bool enabled{false};
    bool adapt{false};
    bool critical{false};         // forecast it, never slow it down
    int sample_ms{1000};
    int horizon_s{10};
    int min_samples{10};
    int consecutive{3};           // risky forecasts needed before acting
    int clear_s{30};              // calm time needed before relaxing
    double cpu_high_pct{90.0};
    // Other processes' share of the machine that counts as contention, when
    // it would also take total CPU to cpu_high_pct.
    double cpu_external_pct{30.0};
    double mem_available_min_mb{512.0};
    double temp_high_c{75.0};
    double latency_factor{1.5};   // over the workload's own early median
    double min_rate_hz{0.05};
};

}  // namespace arise::predictive
