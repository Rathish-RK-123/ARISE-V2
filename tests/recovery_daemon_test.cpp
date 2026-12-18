// The real arised binary, driven with SIGNALS through recovery by the
// test-only fault-injection plugin. All faults are SIMULATED.
#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

class RecoveryDaemon : public ::testing::Test {
protected:
    fs::path dir;
    pid_t pid{-1};

    void SetUp() override {
        dir = fs::temp_directory_path() / ("arise-daemon-" + std::to_string(::getpid()) + "-" +
              ::testing::UnitTest::GetInstance()->current_test_info()->name());
        fs::remove_all(dir);
        fs::create_directories(dir);
        std::ofstream(dir / "model.onnx") << "not a real model";
        std::ofstream(dir / "contract.yaml") << "arise_contract:\n  mission: fault_test\n  version: '1'\n"
            "  workload_type: FaultInjection\n  autostart: false\n"
            "  constraints: {min_rate: 1.0, max_latency_p99_ms: 1000, min_quality_score: 0.1, max_power_w: 10, max_temp_c: 78}\n"
            "  priority_order: [latency]\n  model_degradation_order: [m]\n  models:\n"
            "    - {id: m, path: " << (dir / "model.onnx").string() << ", backend: ONNX, quality_score: 0.9, input_shape: [1]}\n"
            "  degradation_steps: [{action: reduce_fps}]\n  calibration: {n_warmup: 0, n_measure: 3}\n"
            "  policy: {control_interval_ms: 200, prediction_horizon_steps: 0}\n"
            "  safety: {hardware_trip_c: 85, register_kernel_trip: false}\n"
            "  recovery: {failure_threshold: 2, verify_successes: 2, backoff_initial_ms: 50, max_activation_retries: 2}\n";
        set("ok");
    }

    void TearDown() override {
        if (pid > 0) {
            ::kill(pid, SIGKILL);
            ::waitpid(pid, nullptr, 0);
        }
        if (HasFailure()) std::fprintf(stderr, "%s\n%s\n", read("log").c_str(), read("d.jsonl").c_str());
        fs::remove_all(dir);
    }

    void set(const std::string& mode) { std::ofstream(dir / "control") << mode << "\n"; }

    std::string read(const std::string& name) const {
        std::ifstream in(dir / name);
        return {std::istreambuf_iterator<char>(in), {}};
    }

    std::size_t count(const std::string& file, const std::string& what) const {
        const auto text = read(file);
        std::size_t n = 0;
        for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
        return n;
    }

    bool wait_for(const std::string& file, const std::string& what, std::size_t n = 1) {
        const auto deadline = std::chrono::steady_clock::now() + 30s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (count(file, what) >= n) return true;
            std::this_thread::sleep_for(20ms);
        }
        return false;
    }

    void start() {
        pid = ::fork();
        ASSERT_GE(pid, 0);
        if (pid == 0) {
            const int log = ::open((dir / "log").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            ::dup2(log, STDOUT_FILENO);
            ::dup2(log, STDERR_FILENO);
            ::setenv("ARISE_PLUGIN_DIR", ARISE_FAULT_PLUGIN_DIR, 1);
            ::setenv("ARISE_FAULT_CONTROL", (dir / "control").c_str(), 1);
            ::setenv("ARISE_RUN_DIR", (dir / "run").c_str(), 1);
            ::setenv("ARISE_DIAGNOSTICS_PATH", (dir / "d.jsonl").c_str(), 1);
            ::unsetenv("ARISE_RESOURCE_ENFORCEMENT");
            if (::chdir(dir.c_str()) != 0) ::_exit(97);
            ::execl(ARISE_DAEMON_PATH, ARISE_DAEMON_PATH, (dir / "contract.yaml").c_str(), nullptr);
            ::_exit(98);
        }
        ASSERT_TRUE(wait_for("log", "Workload ARMED"));
    }

    void activate() { ::kill(pid, SIGUSR1); }

    // Exit status, or -1 if the daemon did not stop in time.
    int terminate() {
        ::kill(pid, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        int status = 0;
        while (::waitpid(pid, &status, WNOHANG) == 0) {
            if (std::chrono::steady_clock::now() > deadline) return -1;
            std::this_thread::sleep_for(20ms);
        }
        pid = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }
};

TEST_F(RecoveryDaemon, BackendFaultIsRecoveredAndVerified) {
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("fail_until_restart");
    ASSERT_TRUE(wait_for("d.jsonl", "recovery_verified"));
    EXPECT_GE(count("d.jsonl", "restart_backend"), 1U);
    ASSERT_TRUE(wait_for("log", "Inference #", count("log", "Inference #") + 3));
    EXPECT_NE(read("run/status.json").find("HEALTHY"), std::string::npos) << read("run/status.json");
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, PersistentFaultEndsArmedAndDegradedThenCanBeReactivated) {
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("infer_fail");
    ASSERT_TRUE(wait_for("log", "Workload unavailable after failed recovery"));
    EXPECT_NE(read("run/status.json").find("\"lifecycle_state\": \"ARMED\""), std::string::npos);
    EXPECT_NE(read("run/status.json").find("DEGRADED"), std::string::npos);
    const auto starts = count("d.jsonl", "recovery_started");
    std::this_thread::sleep_for(1s);
    EXPECT_EQ(count("d.jsonl", "recovery_started"), starts);  // no restart loop
    EXPECT_EQ(count("log", "Explicit activation accepted"), 1U);
    set("ok");
    const auto before = count("log", "Inference #");
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", before + 3));
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, UnhealthyPluginIsDetectedEvenWhileInferenceSucceeds) {
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("unhealthy");
    ASSERT_TRUE(wait_for("d.jsonl", "recovery_planned"));
    EXPECT_GE(count("d.jsonl", "PLUGIN_UNHEALTHY"), 1U);
    set("ok");
    ASSERT_TRUE(wait_for("d.jsonl", "recovery_verified"));
    EXPECT_EQ(terminate(), 0);
}

// A 1 % CPU limit makes any machine "under pressure"; the pressure is contrived.
TEST_F(RecoveryDaemon, PredictionSlowsTheWorkloadWithoutDisturbingRecovery) {
    std::ofstream(dir / "contract.yaml", std::ios::app)
        << "  predictive: {enabled: true, adapt: true, sample_ms: 100, horizon_s: 1, min_samples: 3, "
           "consecutive: 2, cpu_high_pct: 1, min_rate_hz: 1.0}\n";
    start();
    activate();
    ASSERT_TRUE(wait_for("d.jsonl", "proactive_slowdown"));
    ASSERT_TRUE(wait_for("run/predictive.json", "\"rate_limit_hz\": "));
    set("fail_until_restart");
    ASSERT_TRUE(wait_for("d.jsonl", "recovery_verified"));
    ::kill(pid, SIGUSR2);
    ASSERT_TRUE(wait_for("log", "ACTIVE resources have been released"));
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, InputFailureDoesNotKillTheDaemon) {
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("input_fail");
    ASSERT_TRUE(wait_for("log", "Workload unavailable after failed recovery"));
    EXPECT_GE(count("d.jsonl", "INPUT_UNAVAILABLE"), 1U);
    EXPECT_EQ(count("d.jsonl", "restart_backend"), 0U);
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, ActivationFailureIsRetriedWithABoundThenLeftArmed) {
    set("start_fail");
    start();
    activate();
    ASSERT_TRUE(wait_for("d.jsonl", "activation retries exhausted"));
    std::this_thread::sleep_for(1s);
    EXPECT_EQ(count("log", "Explicit activation accepted"), 3U);  // one request, two retries
    set("ok");
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, SigtermDuringRecoveryExitsCleanly) {
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("infer_fail");
    ASSERT_TRUE(wait_for("d.jsonl", "recovery_planned"));
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, RepeatedActivationWithFaultsStaysStable) {
    start();
    for (std::size_t cycle = 1; cycle <= 4; ++cycle) {
        set("ok");
        const auto before = count("log", "Inference #");
        activate();
        ASSERT_TRUE(wait_for("log", "Inference #", before + 2)) << "cycle " << cycle;
        set("infer_fail");
        // Each cycle must record its fault afresh, not fold it into the last one.
        ASSERT_TRUE(wait_for("d.jsonl", "\"fault\":\"INFERENCE_FAILURE\",\"category\"", cycle));
        ASSERT_TRUE(wait_for("d.jsonl", "recovery_planned", cycle));
        ::kill(pid, SIGUSR2);
        ASSERT_TRUE(wait_for("log", "resources have been released", cycle));
    }
    EXPECT_EQ(terminate(), 0);
}

TEST_F(RecoveryDaemon, HungBackendIsReportedRatherThanLookingHealthy) {
    auto contract = read("contract.yaml");
    contract.replace(contract.find("max_activation_retries: 2"), 25, "inference_timeout_ms: 200");
    std::ofstream(dir / "contract.yaml") << contract;
    start();
    activate();
    ASSERT_TRUE(wait_for("log", "Inference #", 2));
    set("hang");
    ASSERT_TRUE(wait_for("d.jsonl", "EXECUTION_STALLED"));
    set("ok");  // let the call return so shutdown can finish
    EXPECT_EQ(terminate(), 0);
}

} // namespace
