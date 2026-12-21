// Forecasting, scheduling and the proactive rule, driven with a synthetic clock
// and SIMULATED samples.
#include <algorithm>
#include <gtest/gtest.h>

#include "arise/policy_engine.hpp"
#include "arise/predictive/predictive_manager.hpp"

#include <filesystem>
#include <fstream>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace arise;
using namespace arise::predictive;

namespace {
struct TempDir {
    fs::path path = fs::temp_directory_path() / ("arise-predict-" + std::to_string(::getpid()) + "-" +
                    ::testing::UnitTest::GetInstance()->current_test_info()->name());
    TempDir() { fs::remove_all(path); fs::create_directories(path); }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
    void write(const std::string& file, const std::string& text) const {
        fs::create_directories((path / file).parent_path());
        std::ofstream(path / file) << text;
    }
    std::string read(const std::string& file) const {
        std::ifstream in(path / file);
        return {std::istreambuf_iterator<char>(in), {}};
    }
};

PredictiveSpec spec(const bool adapt = true) {
    PredictiveSpec s;
    s.enabled = true;
    s.adapt = adapt;
    s.horizon_s = 5;
    s.min_samples = 5;
    s.consecutive = 3;
    s.clear_s = 10;
    return s;
}

struct Harness {
    TempDir dir;
    std::shared_ptr<diagnostics::FaultManager> faults =
        std::make_shared<diagnostics::FaultManager>(nullptr, dir.path / "d.jsonl");
    PredictiveManager manager;
    double time{0.0};
    explicit Harness(const PredictiveSpec& s = spec())
        : manager(s, faults, "llm", dir.path / "predictive.json", 4) {}
    void step(const std::optional<double> cpu, const std::optional<double> mem = 4000.0) {
        SystemSample sample;
        sample.time_s = time += 1.0;
        sample.cpu_pct = cpu;
        sample.mem_available_mb = mem;
        manager.observe_inference(sample.time_s, 2000.0, 7.0);
        manager.tick(sample);
    }
};
}  // namespace

TEST(Forecaster, ExtrapolatesATrendAndNeedsTwoSamples) {
    Forecaster f;
    f.observe(0, 10);
    EXPECT_FALSE(f.forecast(5));
    for (int t = 1; t <= 120; ++t) f.observe(t, 10 + 2.0 * t);
    ASSERT_TRUE(f.forecast(5));
    EXPECT_NEAR(*f.forecast(5), 10 + 2.0 * 125, 3.0);
    const auto count = f.count();
    f.observe(120, 1e9);                                   // no time has passed
    f.observe(121, std::numeric_limits<double>::quiet_NaN());  // not a measurement
    EXPECT_EQ(f.count(), count);
}

TEST(ForecastScorer, ComparesWithRealityAndWithNoChange) {
    ForecastScorer scorer;
    scorer.expect(5, 95, 50, 95);   // predicted risk, real
    scorer.expect(6, 95, 50, 95);   // predicted risk, false alarm
    scorer.expect(7, 50, 50, 50);   // missed
    scorer.expect(8, 50, 50, 50);   // correctly calm
    scorer.settle(4, 0, 90, true);
    EXPECT_EQ(scorer.score().evaluated, 0U);
    scorer.settle(5, 92, 90, true);
    scorer.settle(6, 40, 90, true);
    scorer.settle(7, 99, 90, true);
    scorer.settle(8, 50, 90, true);
    const auto& s = scorer.score();
    EXPECT_EQ(s.true_positive, 1U);
    EXPECT_EQ(s.false_positive, 1U);
    EXPECT_EQ(s.false_negative, 1U);
    EXPECT_EQ(s.true_negative, 1U);
    EXPECT_DOUBLE_EQ(s.mae(), (3 + 55 + 49 + 0) / 4.0);
    EXPECT_DOUBLE_EQ(s.naive_mae(), (42 + 10 + 49 + 0) / 4.0);
}

TEST(ForecastScorer, DropsTheTrendWhenItDoesWorseThanNoChange) {
    ForecastScorer steps, ramp;
    for (int i = 0; i < 40; ++i) {
        const double now = i % 8 < 4 ? 20 : 100;   // square-wave load
        steps.expect(i, 0, now, now == 20 ? 0 : 180);
        steps.settle(i, now, 90, true);
        ramp.expect(i, i + 5, i, i + 5);
        ramp.settle(i, i + 5, 90, true);
    }
    EXPECT_FALSE(steps.trend_useful());
    EXPECT_TRUE(ramp.trend_useful());
}

TEST(SystemSampler, ReportsOnlyWhatItCanRead) {
    TempDir root;
    SystemSampler sampler(root.path);
    auto sample = sampler.read(1);
    EXPECT_FALSE(sample.cpu_pct || sample.mem_available_mb || sample.cpu_freq_mhz || sample.under_voltage);

    root.write("proc/stat", "cpu 100 0 100 800 0 0 0 0 0 0\n");
    root.write("proc/meminfo", "MemTotal:  8000000 kB\nMemAvailable:  2048000 kB\n");
    root.write("sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq", "600000\n");
    root.write("sys/class/hwmon/hwmon1/name", "rpi_volt\n");
    root.write("sys/class/hwmon/hwmon1/in0_lcrit_alarm", "1\n");
    sample = sampler.read(2);
    EXPECT_FALSE(sample.cpu_pct) << "one reading gives no utilisation";
    EXPECT_DOUBLE_EQ(*sample.mem_available_mb, 2000.0);
    EXPECT_DOUBLE_EQ(*sample.cpu_freq_mhz, 600.0);
    EXPECT_TRUE(*sample.under_voltage);
    root.write("proc/stat", "cpu 175 0 100 825 0 0 0 0 0 0\n");
    EXPECT_DOUBLE_EQ(*sampler.read(3).cpu_pct, 75.0);
}

// ARISE's overhead (the daemon), the workload (its plugin worker) and everything
// else must be told apart: only the last is outside pressure.
TEST(SystemSampler, SeparatesDaemonWorkloadAndTheRestOfTheSystem) {
    TempDir root;
    // /proc/<pid>/stat: fields 14 and 15 are utime and stime.
    const auto stat = [](const int user, const int system) {
        return "1 (x) S 0 0 0 0 0 0 0 0 0 0 " + std::to_string(user) + " " + std::to_string(system) + " 0 0 20 0 1 0 0 0 0\n";
    };
    root.write("proc/stat", "cpu 100 0 100 800 0 0 0 0 0 0\n");
    root.write("proc/self/stat", stat(10, 0));
    root.write("proc/4242/stat", stat(50, 0));
    SystemSampler sampler(root.path);
    (void)sampler.read(1, 4242);
    // Over the interval: 1000 ticks of CPU time system-wide (400 busy), the daemon used 20, the worker 200.
    root.write("proc/stat", "cpu 300 0 200 1500 0 0 0 0 0 0\n");
    root.write("proc/self/stat", stat(30, 0));
    root.write("proc/4242/stat", stat(250, 0));
    const auto sample = sampler.read(2, 4242);
    ASSERT_TRUE(sample.cpu_pct && sample.self_cpu_pct && sample.worker_cpu_pct);
    EXPECT_NEAR(*sample.cpu_pct, 100.0 * 300.0 / 1000.0, 1e-9);
    EXPECT_NEAR(*sample.worker_cpu_pct, 20.0, 1e-9);                       // the workload
    EXPECT_NEAR(*sample.self_cpu_pct - *sample.worker_cpu_pct, 2.0, 1e-9);  // ARISE overhead
    EXPECT_NEAR(*sample.cpu_pct - *sample.self_cpu_pct, 8.0, 1e-9);        // everything else
}

TEST(Scheduler, ServesCriticalFirstAndKeepsMinimums) {
    const std::vector<WorkloadDemand> demands{
        {"background", 2, false, 1.0, 4.0, 0.5},
        {"control", 5, true, 1.0, 2.0, 0.0},
        {"vision", 8, false, 1.0, 4.0, 0.5}};
    const auto plan = plan_rates(demands, 4.0);
    EXPECT_DOUBLE_EQ(plan[1].rate_hz, 2.0);
    EXPECT_FALSE(plan[1].reduced);
    EXPECT_DOUBLE_EQ(plan[2].rate_hz, 2.0);  // what is left goes to priority 8
    EXPECT_DOUBLE_EQ(plan[0].rate_hz, 0.5);  // and nobody is starved
    const auto again = plan_rates(demands, 4.0);
    for (std::size_t i = 0; i < plan.size(); ++i) EXPECT_DOUBLE_EQ(plan[i].rate_hz, again[i].rate_hz);
    EXPECT_DOUBLE_EQ(plan_rates(demands, 100.0)[0].rate_hz, 4.0);
}

TEST(Scheduler, EqualPrioritiesShareFairlyRegardlessOfOrder) {
    // Three equals competing for 3 cores: each wants 2 but they may not all have it.
    std::vector<WorkloadDemand> demands{
        {"a", 5, false, 1.0, 2.0, 0.1}, {"b", 5, false, 1.0, 2.0, 0.1}, {"c", 5, false, 1.0, 2.0, 0.1}};
    const auto plan = plan_rates(demands, 3.0);
    for (const auto& a : plan) EXPECT_NEAR(a.rate_hz, 1.0, 1e-9) << a.id;
    std::reverse(demands.begin(), demands.end());
    const auto reversed = plan_rates(demands, 3.0);
    for (const auto& a : reversed) EXPECT_NEAR(a.rate_hz, 1.0, 1e-9) << a.id;
}

TEST(Scheduler, SmallDemandsAreSatisfiedAndTheirSurplusIsShared) {
    // The small workload needs only 0.5 core; the two large ones split the other 2.5.
    const std::vector<WorkloadDemand> demands{
        {"small", 5, false, 1.0, 0.5, 0.0}, {"big1", 5, false, 1.0, 4.0, 0.0}, {"big2", 5, false, 1.0, 4.0, 0.0}};
    const auto plan = plan_rates(demands, 3.0);
    EXPECT_NEAR(plan[0].rate_hz, 0.5, 1e-9);
    EXPECT_FALSE(plan[0].reduced);
    EXPECT_NEAR(plan[1].rate_hz, 1.25, 1e-9);
    EXPECT_NEAR(plan[2].rate_hz, 1.25, 1e-9);
    double used = 0;
    for (const auto& a : plan) used += a.rate_hz;
    EXPECT_LE(used, 3.0 + 1e-9);
}

TEST(Scheduler, HigherPriorityStillBeatsLowerAndMinimumsHold) {
    const std::vector<WorkloadDemand> demands{
        {"low1", 3, false, 1.0, 4.0, 0.25}, {"low2", 3, false, 1.0, 4.0, 0.25}, {"high", 9, false, 1.0, 3.0, 0.5}};
    const auto plan = plan_rates(demands, 3.0);
    EXPECT_NEAR(plan[2].rate_hz, 3.0, 1e-9);   // the high priority takes the whole budget
    EXPECT_NEAR(plan[0].rate_hz, 0.25, 1e-9);  // the minimums survive
    EXPECT_NEAR(plan[1].rate_hz, 0.25, 1e-9);
}

TEST(ProactivePolicy, PriorityAndHysteresis) {
    const auto s = spec();
    ProactiveContext c;
    c.adapt_allowed = true;
    c.sustained_risk = true;
    c.since_change_s = 100;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 1);
    c.level = 2;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 2) << "bounded";
    c.level = 1;
    c.recovering = true;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 1) << "recovery is not disturbed";
    c.recovering = false;
    c.critical = true;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 0);
    c.critical = false;
    c.adapt_allowed = false;
    EXPECT_STREQ(PolicyEngine::select_proactive(c, s).reason, "risk_observed_only");
    c.adapt_allowed = true;
    c.sustained_risk = false;
    c.calm_for_s = 5;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 1);
    c.calm_for_s = 20;
    EXPECT_EQ(PolicyEngine::select_proactive(c, s).level, 0);
}

TEST(PredictiveManager, ActsOnARisingTrendBeforeTheLimit) {
    Harness h;
    double cpu = 40;
    while (cpu < 89 && !h.manager.rate_limit_hz()) h.step(cpu += 3);
    ASSERT_TRUE(h.manager.rate_limit_hz()) << "no slowdown before the 90 % limit";
    EXPECT_LT(cpu, 90.0);
    EXPECT_LT(*h.manager.rate_limit_hz(), 0.5);  // 2 s latency: back to back is 0.5 Hz
    const auto history = h.dir.read("d.jsonl");
    EXPECT_NE(history.find("proactive_slowdown"), std::string::npos);
    EXPECT_NE(history.find("confidence="), std::string::npos);
    EXPECT_NE(h.dir.read("predictive.json").find("\"mode\": \"adapt\""), std::string::npos);
    for (int i = 0; i < 6; ++i) h.step(30.0);
    EXPECT_NE(h.dir.read("d.jsonl").find("prediction_outcome"), std::string::npos);
}

// Regression: the workload's own CPU use used to be read as external system
// pressure, so a busy TinyLlama made ARISE slow TinyLlama.
TEST(PredictiveManager, OwnCpuIsNotMistakenForExternalPressure) {
    Harness h;
    for (int i = 0; i < 40; ++i) {
        SystemSample sample;
        sample.time_s = h.time += 1.0;
        sample.cpu_pct = 95.0;       // the whole machine looks busy...
        sample.self_cpu_pct = 94.0;  // ...but it is all the workload
        sample.mem_available_mb = 4000.0;
        h.manager.observe_inference(sample.time_s, 2000.0, 7.0);
        h.manager.tick(sample);
    }
    EXPECT_FALSE(h.manager.rate_limit_hz()) << "own load must not trigger a slowdown";
    EXPECT_EQ(h.dir.read("d.jsonl").find("proactive_slowdown"), std::string::npos);
    EXPECT_NE(h.dir.read("predictive.json").find("\"cpu_signal\""), std::string::npos);
}

TEST(PredictiveManager, ExternalCpuPressureStillTriggersAnAdaptation) {
    Harness h;
    double external = 10;
    for (int i = 0; i < 60 && !h.manager.rate_limit_hz(); ++i) {
        SystemSample sample;
        sample.time_s = h.time += 1.0;
        sample.self_cpu_pct = 40.0;
        sample.cpu_pct = std::min(100.0, 40.0 + (external += 4.0));  // someone else is ramping up
        sample.mem_available_mb = 4000.0;
        h.manager.observe_inference(sample.time_s, 2000.0, 7.0);
        h.manager.tick(sample);
    }
    EXPECT_TRUE(h.manager.rate_limit_hz()) << "external load rising past the limit must be acted on";
}

TEST(PredictiveManager, RelaxesAfterACalmPeriod) {
    Harness h;
    for (int i = 0; i < 12; ++i) h.step(99.0);
    ASSERT_GT(h.manager.status().level, 0);
    for (int i = 0; i < 80; ++i) h.step(20.0);
    EXPECT_EQ(h.manager.status().level, 0);
    EXPECT_FALSE(h.manager.rate_limit_hz());
    EXPECT_NE(h.dir.read("d.jsonl").find("proactive_relax"), std::string::npos);
}

TEST(PredictiveManager, SlowerInferencesWhileSlowedDoNotCompoundTheSlowdown) {
    Harness h;
    for (int i = 0; i < 30; ++i) h.step(99.0);
    ASSERT_EQ(h.manager.status().level, 2);
    const auto limit = h.manager.rate_limit_hz();
    for (int i = 0; i < 10; ++i) h.manager.observe_inference(h.time, 20000.0, 70.0);
    h.step(99.0);
    EXPECT_DOUBLE_EQ(*h.manager.rate_limit_hz(), *limit);
}

TEST(PredictiveManager, ObserveModeAndCriticalWorkloadsAreNeverSlowed) {
    Harness observer(spec(false));
    auto critical_spec = spec();
    critical_spec.critical = true;
    Harness critical(critical_spec);
    for (int i = 0; i < 40; ++i) { observer.step(99.0); critical.step(99.0); }
    EXPECT_FALSE(observer.manager.rate_limit_hz());
    EXPECT_FALSE(critical.manager.rate_limit_hz());
    EXPECT_EQ(observer.manager.status().reason, "risk_observed_only");
    const auto score = observer.manager.score(Metric::Cpu);
    EXPECT_GT(score.true_positive, 20U);
    EXPECT_EQ(score.false_positive, 0U);
}

TEST(PredictiveManager, HoldsDuringRecovery) {
    Harness h;
    h.manager.set_recovering(true);
    for (int i = 0; i < 20; ++i) h.step(99.0);
    EXPECT_FALSE(h.manager.rate_limit_hz());
}

TEST(PredictiveManager, HandlesMissingDataAndBoundsItsHistory) {
    Harness h;
    for (std::size_t i = 0; i < PredictiveManager::kHistory + 50; ++i) h.step(std::nullopt, std::nullopt);
    EXPECT_EQ(h.manager.history_size(), PredictiveManager::kHistory);
    EXPECT_FALSE(h.manager.rate_limit_hz());
    for (const auto& p : h.manager.status().predictions) EXPECT_EQ(p.metric, Metric::Latency);
}

TEST(PredictiveManager, WarnsOfMemoryExhaustionAndUnderVoltage) {
    Harness h;
    double mem = 1500;
    for (int i = 0; i < 25 && !h.manager.rate_limit_hz(); ++i) h.step(20.0, mem -= 60);
    EXPECT_TRUE(h.manager.rate_limit_hz());
    EXPECT_GT(mem, 512.0);
    SystemSample sample;
    sample.time_s = h.time + 1;
    sample.under_voltage = true;
    h.manager.tick(sample);
    EXPECT_TRUE(h.faults->open_fault(diagnostics::FaultCode::UnderVoltage, "llm"));
    sample.time_s += 1;
    sample.under_voltage = false;
    h.manager.tick(sample);
    EXPECT_FALSE(h.faults->open_fault(diagnostics::FaultCode::UnderVoltage, "llm"));
}

TEST(PredictiveManager, SamplerThreadStartsAndStops) {
    Harness h;
    h.manager.start();
    h.manager.stop();
    h.manager.start();
    ::usleep(50000);
    h.manager.stop();
    EXPECT_GE(h.manager.history_size(), 1U);
}
