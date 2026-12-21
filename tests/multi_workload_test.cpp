// Several arised processes running at once, each with its own isolated plugin
// worker. A daemon runs one workload, so this is how concurrent workloads are
// exercised today. x86 only; every fault is SIMULATED by the test-only plugin.
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

class Instance {
public:
    Instance(const std::string& name, const std::string& extra_recovery = "") {
        dir_ = fs::temp_directory_path() / ("arise-multi-" + std::to_string(::getpid()) + "-" + name);
        fs::remove_all(dir_);
        fs::create_directories(dir_);
        std::ofstream(dir_ / "model.onnx") << "not a real model";
        std::ofstream(dir_ / "contract.yaml") << "arise_contract:\n  mission: " << name << "\n  version: '1'\n"
            "  workload_type: FaultInjection\n  autostart: false\n"
            "  constraints: {min_rate: 1.0, max_latency_p99_ms: 1000, min_quality_score: 0.1, max_power_w: 10, max_temp_c: 78}\n"
            "  priority_order: [latency]\n  model_degradation_order: [m]\n  models:\n"
            "    - {id: m, path: " << (dir_ / "model.onnx").string() << ", backend: ONNX, quality_score: 0.9, input_shape: [1]}\n"
            "  degradation_steps: [{action: reduce_fps}]\n  calibration: {n_warmup: 0, n_measure: 3}\n"
            "  policy: {control_interval_ms: 200, prediction_horizon_steps: 0}\n"
            "  safety: {hardware_trip_c: 85, register_kernel_trip: false}\n"
            "  recovery: {failure_threshold: 2, verify_successes: 2, backoff_initial_ms: 50, max_activation_retries: 2" << extra_recovery << "}\n";
        set("ok");
    }
    ~Instance() {
        if (pid_ > 0) { ::kill(pid_, SIGKILL); ::waitpid(pid_, nullptr, 0); }
        if (testing::Test::HasFailure()) std::fprintf(stderr, "---- %s\n%s\n", dir_.c_str(), read("d.jsonl").c_str());
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    void set(const std::string& mode) { std::ofstream(dir_ / "control") << mode << "\n"; }
    std::string read(const std::string& name) const {
        std::ifstream in(dir_ / name);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    std::size_t count(const std::string& file, const std::string& what) const {
        const auto text = read(file);
        std::size_t n = 0;
        for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++n;
        return n;
    }
    bool wait_for(const std::string& file, const std::string& what, std::size_t n = 1, std::chrono::seconds limit = 40s) const {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (std::chrono::steady_clock::now() < deadline) {
            if (count(file, what) >= n) return true;
            std::this_thread::sleep_for(20ms);
        }
        return false;
    }
    void start() {
        pid_ = ::fork();
        ASSERT_GE(pid_, 0);
        if (pid_ == 0) {
            const int log = ::open((dir_ / "log").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
            ::dup2(log, STDOUT_FILENO);
            ::dup2(log, STDERR_FILENO);
            ::setenv("ARISE_PLUGIN_DIR", ARISE_FAULT_PLUGIN_DIR, 1);
            ::setenv("ARISE_FAULT_CONTROL", (dir_ / "control").c_str(), 1);
            ::setenv("ARISE_RUN_DIR", (dir_ / "run").c_str(), 1);
            ::setenv("ARISE_DIAGNOSTICS_PATH", (dir_ / "d.jsonl").c_str(), 1);
            ::setenv("ARISE_PLUGIN_ISOLATION", "process", 1);
            ::setenv("ARISE_RELEASE_GRACE_MS", "300", 1);
            ::unsetenv("ARISE_RESOURCE_ENFORCEMENT");
            if (::chdir(dir_.c_str()) != 0) ::_exit(97);
            ::execl(ARISE_DAEMON_PATH, ARISE_DAEMON_PATH, (dir_ / "contract.yaml").c_str(), nullptr);
            ::_exit(98);
        }
        ASSERT_TRUE(wait_for("log", "Workload ARMED"));
    }
    void activate() const { ::kill(pid_, SIGUSR1); }
    void deactivate() const { ::kill(pid_, SIGUSR2); }
    bool alive() const { return pid_ > 0 && ::kill(pid_, 0) == 0; }
    pid_t pid() const { return pid_; }
    std::size_t inferences() const { return count("log", "Inference #"); }

    pid_t worker() const {
        for (const auto& entry : fs::directory_iterator("/proc")) {
            const auto name = entry.path().filename().string();
            if (name.find_first_not_of("0123456789") != std::string::npos) continue;
            std::ifstream stat(entry.path() / "stat");
            std::string line;
            std::getline(stat, line);
            const auto close = line.rfind(')');
            char state = 0;
            long ppid = 0;
            if (close != std::string::npos && std::sscanf(line.c_str() + close + 1, " %c %ld", &state, &ppid) == 2 &&
                ppid == pid_ && state != 'Z') return static_cast<pid_t>(std::stol(name));
        }
        return -1;
    }
    int terminate() {
        ::kill(pid_, SIGTERM);
        const auto deadline = std::chrono::steady_clock::now() + 10s;
        int status = 0;
        while (::waitpid(pid_, &status, WNOHANG) == 0) {
            if (std::chrono::steady_clock::now() > deadline) return -1;
            std::this_thread::sleep_for(20ms);
        }
        pid_ = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    }

private:
    fs::path dir_;
    pid_t pid_{-1};
};

TEST(MultiWorkload, ConcurrentWorkloadsMakeComparableProgress) {
    Instance a("a"), b("b"), c("c");
    for (auto* instance : {&a, &b, &c}) instance->start();
    for (auto* instance : {&a, &b, &c}) instance->activate();
    for (auto* instance : {&a, &b, &c}) ASSERT_TRUE(instance->wait_for("log", "Inference #", 10));
    const std::size_t counts[] = {a.inferences(), b.inferences(), c.inferences()};
    const auto [low, high] = std::minmax_element(std::begin(counts), std::end(counts));
    EXPECT_GE(*low * 2, *high) << "no workload may run at less than half the pace of another";
    EXPECT_NE(a.worker(), b.worker());
    for (auto* instance : {&a, &b, &c}) EXPECT_EQ(instance->terminate(), 0);
}

TEST(MultiWorkload, OneWorkloadsCrashLeavesTheOthersUntouchedAndItRecovers) {
    Instance victim("victim"), neighbour("neighbour");
    victim.start();
    neighbour.start();
    victim.activate();
    neighbour.activate();
    ASSERT_TRUE(victim.wait_for("log", "Inference #", 3));
    ASSERT_TRUE(neighbour.wait_for("log", "Inference #", 3));
    const auto neighbour_worker = neighbour.worker();
    ASSERT_GT(neighbour_worker, 0);

    victim.set("crash");
    ASSERT_TRUE(victim.wait_for("log", "plugin worker crashed"));
    victim.set("ok");
    ASSERT_TRUE(victim.wait_for("d.jsonl", "recovery_verified"));
    ASSERT_TRUE(victim.wait_for("log", "Inference #", victim.inferences() + 3));

    EXPECT_TRUE(neighbour.alive());
    EXPECT_EQ(neighbour.worker(), neighbour_worker) << "the neighbour's worker was never restarted";
    EXPECT_EQ(neighbour.count("d.jsonl", "fault_detected"), 0U) << "the neighbour saw no fault";
    EXPECT_EQ(neighbour.count("log", "plugin worker crashed"), 0U);
    EXPECT_EQ(victim.terminate(), 0);
    EXPECT_EQ(neighbour.terminate(), 0);
}

TEST(MultiWorkload, ExternallyKilledWorkerRecoversWithoutAffectingAnotherWorkload) {
    Instance one("one"), two("two");
    one.start();
    two.start();
    one.activate();
    two.activate();
    ASSERT_TRUE(one.wait_for("log", "Inference #", 3));
    ASSERT_TRUE(two.wait_for("log", "Inference #", 3));
    const auto victim_worker = one.worker();
    ASSERT_GT(victim_worker, 0);
    const auto two_before = two.inferences();
    ::kill(victim_worker, SIGKILL);  // an outside actor (OOM killer, an operator) ends it
    ASSERT_TRUE(one.wait_for("d.jsonl", "recovery_verified"));
    EXPECT_NE(one.worker(), victim_worker);
    EXPECT_TRUE(one.alive());
    EXPECT_GT(two.inferences(), two_before) << "the other workload kept running throughout";
    EXPECT_EQ(two.count("d.jsonl", "fault_detected"), 0U);
    EXPECT_EQ(one.terminate(), 0);
    EXPECT_EQ(two.terminate(), 0);
}

TEST(MultiWorkload, HungWorkloadIsCancelledWhileTheOtherKeepsRunning) {
    Instance hung("hung", ", inference_timeout_ms: 400"), healthy("healthy");
    hung.start();
    healthy.start();
    hung.activate();
    healthy.activate();
    ASSERT_TRUE(hung.wait_for("log", "Inference #", 3));
    ASSERT_TRUE(healthy.wait_for("log", "Inference #", 3));
    const auto before = healthy.inferences();
    const auto began = std::chrono::steady_clock::now();
    hung.set("hard_hang");
    ASSERT_TRUE(hung.wait_for("log", "was cancelled after"));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
    // The loop runs at about 5 Hz; allow it to lose up to half of that while its neighbour hangs.
    EXPECT_GE(static_cast<double>(healthy.inferences() - before), 0.5 * 5.0 * seconds - 1.0)
        << "the healthy workload was slowed by the hang (" << seconds << " s)";
    hung.set("ok");
    ASSERT_TRUE(hung.wait_for("log", "Inference #", hung.inferences() + 3));
    EXPECT_EQ(hung.terminate(), 0);
    EXPECT_EQ(healthy.terminate(), 0);
}

TEST(MultiWorkload, ReleasingOneWorkloadDoesNotStopTheOther) {
    Instance one("rel-one"), two("rel-two");
    one.start();
    two.start();
    one.activate();
    two.activate();
    ASSERT_TRUE(one.wait_for("log", "Inference #", 3));
    ASSERT_TRUE(two.wait_for("log", "Inference #", 3));
    one.deactivate();
    ASSERT_TRUE(one.wait_for("log", "resources have been released"));
    EXPECT_EQ(one.worker(), -1);
    const auto before = two.inferences();
    ASSERT_TRUE(two.wait_for("log", "Inference #", before + 5));
    one.activate();  // and it can come back
    ASSERT_TRUE(one.wait_for("log", "Inference #", one.inferences() + 3));
    EXPECT_EQ(one.terminate(), 0);
    EXPECT_EQ(two.terminate(), 0);
}

} // namespace
