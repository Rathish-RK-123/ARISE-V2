// Phase 5 logic tests. All faults here are SIMULATED.
#include "arise/action_executor.hpp"
#include "arise/policy_engine.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
#include <unistd.h>

using namespace arise;
using namespace arise::diagnostics;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace {

fs::path scratch(const std::string& name) {
    const auto dir = fs::temp_directory_path() / ("arise-fault-" + std::to_string(::getpid()) + "-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

std::string slurp(const fs::path& path) {
    std::ifstream in(path);
    return {std::istreambuf_iterator<char>(in), {}};
}

std::size_t occurrences(const std::string& text, const std::string& what) {
    std::size_t count = 0;
    for (auto at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++count;
    return count;
}

struct FakeClock {
    std::chrono::steady_clock::time_point now{std::chrono::hours(1)};
    FaultManager::Clock fn() { return [this] { return now; }; }
};

struct Fixture {
    FakeClock clock;
    fs::path history = scratch("history") / "diagnostics.jsonl";
    FaultManager faults{nullptr, history, clock.fn()};
    std::optional<std::string> unhealthy;
    RecoverySpec spec;

    Fixture() {
        spec.failure_threshold = 2;
        spec.verify_successes = 3;
    }
    RecoveryManager manager(RecoveryManager::Capabilities capabilities = {true, true}) {
        return {spec, faults, "w", capabilities, [this] { return unhealthy; }, clock.fn()};
    }
    static void fail(RecoveryManager& m, int times, FaultCode code = FaultCode::InferenceFailure) {
        for (int i = 0; i < times; ++i) m.report_failure(code, "backend", "injected");
    }
    static void succeed(RecoveryManager& m, int times) {
        for (int i = 0; i < times; ++i) m.report_success();
    }
    // Runs the next planned action, after any backoff.
    RecoveryAction run(RecoveryManager& m, bool ok = true) {
        auto d = m.next();
        if (d.kind == Directive::Kind::Hold) {
            clock.now += 60s;
            d = m.next();
        }
        EXPECT_EQ(d.kind, Directive::Kind::Execute);
        m.action_completed(ok, "");
        return d.action;
    }
};

TEST(FaultModel, CategoriesAndSeverities) {
    EXPECT_EQ(traits(FaultCode::InferenceTimeout).category, FaultCategory::Inference);
    EXPECT_EQ(traits(FaultCode::AllocationFailure).category, FaultCategory::Memory);
    EXPECT_EQ(traits(FaultCode::MemoryPressure).severity, Severity::Warning);
    EXPECT_EQ(traits(FaultCode::ResourceControlFailure).severity, Severity::Critical);
    EXPECT_FALSE(traits(FaultCode::ResourceControlFailure).recoverable);
    EXPECT_EQ(traits(FaultCode::Unknown).severity, Severity::Unknown);
}

TEST(FaultManager, OneContinuousConditionIsOneFault) {
    Fixture f;
    const auto first = f.faults.raise(FaultCode::InferenceFailure, "w", "backend", "a \"quoted\"\nline");
    const auto again = f.faults.raise(FaultCode::InferenceFailure, "w", "backend", "a \"quoted\"\nline");
    EXPECT_EQ(first.id, again.id);
    EXPECT_EQ(again.occurrences, 2U);
    EXPECT_EQ(again.evidence.size(), 1U);
    EXPECT_NE(f.faults.raise(FaultCode::InferenceFailure, "other", "backend", "x").id, first.id);
    const auto history = slurp(f.history);
    EXPECT_EQ(occurrences(history, "fault_detected"), 2U);
    EXPECT_NE(history.find("a \\\"quoted\\\" line"), std::string::npos) << history;
    f.faults.set_resolution(FaultCode::InferenceFailure, "w", Resolution::Resolved);
    EXPECT_NE(f.faults.raise(FaultCode::InferenceFailure, "w", "backend", "new episode").id, first.id);
}

TEST(FaultManager, DiagnosisUsesOnlyRecentObservedSignals) {
    Fixture f;
    EXPECT_EQ(f.faults.raise(FaultCode::InferenceTimeout, "a", "b", "t").diagnosis.confidence, "none");
    f.faults.signal(Signal::CpuPressure, "");
    const auto one = f.faults.raise(FaultCode::InferenceTimeout, "b", "b", "t");
    EXPECT_EQ(one.diagnosis.confidence, "low");
    f.faults.signal(Signal::MemoryPressure, "");
    const auto two = f.faults.raise(FaultCode::InferenceTimeout, "c", "b", "t");
    EXPECT_EQ(two.diagnosis.confidence, "medium");
    EXPECT_EQ(two.diagnosis.probable_cause, "resource contention delaying inference");
    f.clock.now += 61s;  // outside the correlation window
    EXPECT_EQ(f.faults.raise(FaultCode::InferenceTimeout, "d", "b", "t").diagnosis.confidence, "none");
}

TEST(FaultManager, HistoryIsRotated) {
    Fixture f;
    std::ofstream(f.history) << std::string(FaultManager::kMaxHistoryBytes + 1, 'x');
    f.faults.raise(FaultCode::Unknown, "w", "s", "e");
    EXPECT_TRUE(fs::exists(f.history.string() + ".1"));
    EXPECT_LT(fs::file_size(f.history), 1000U);
}

TEST(PressureMonitor, NeedsSustainedPressureAndNeverInventsReadings) {
    Fixture f;
    const auto dir = scratch("psi");
    PressureMonitor monitor(dir);
    for (int i = 0; i < 10; ++i) monitor.sample(f.faults, "w");  // files absent
    EXPECT_EQ(f.faults.open_count(), 0U);
    std::ofstream(dir / "memory") << "some avg10=25.00 avg60=1.00 avg300=0.00 total=1\n";
    for (int i = 0; i < PressureMonitor::kSustainedSamples - 1; ++i) monitor.sample(f.faults, "w");
    EXPECT_EQ(f.faults.open_count(), 0U);
    monitor.sample(f.faults, "w");
    EXPECT_TRUE(f.faults.open_fault(FaultCode::MemoryPressure, "w"));
    std::ofstream(dir / "memory") << "some avg10=0.00 avg60=1.00 avg300=0.00 total=1\n";
    for (int i = 0; i < PressureMonitor::kSustainedSamples; ++i) monitor.sample(f.faults, "w");
    EXPECT_EQ(f.faults.open_count(), 0U);
}

TEST(RecoveryPolicy, LeastDisruptiveFirstAndBounded) {
    const RecoverySpec limits;
    RecoveryContext c{.code = FaultCode::InferenceFailure, .can_restart_backend = true, .can_restart_workload = true};
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::Adapt);
    c.adaptations = 1;
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::RestartBackend);
    c.thermal_critical = true;
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::Defer);
    c.thermal_critical = false;
    c.backend_restarts = limits.max_backend_restarts;
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::RestartWorkload);
    c.workload_restarts = limits.max_workload_restarts;
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::Degrade);

    c = {.code = FaultCode::InputUnavailable, .can_restart_backend = true, .can_restart_workload = true,
         .adaptations = 1};
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::RestartWorkload);
    c.can_restart_workload = false;  // capability detection
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::Degrade);
    c = {.code = FaultCode::ResourceControlFailure};
    EXPECT_EQ(PolicyEngine::select_recovery(c, limits), RecoveryAction::Degrade);
}

TEST(RecoveryManager, IsolatedFailureIsRecordedNotActedOn) {
    Fixture f;
    auto m = f.manager();
    f.fail(m, 1);
    f.succeed(m, 1);
    f.fail(m, 1);
    EXPECT_EQ(m.next().kind, Directive::Kind::Run);
    EXPECT_FALSE(m.recovering());
    EXPECT_EQ(slurp(f.history).find("recovery_planned"), std::string::npos);
}

TEST(RecoveryManager, ActionAloneIsNotRecovery) {
    Fixture f;
    auto m = f.manager();
    f.fail(m, 2);
    EXPECT_EQ(f.run(m), RecoveryAction::Adapt);
    EXPECT_EQ(m.rate_limit_hz(), 1.0);
    f.succeed(m, 2);
    EXPECT_TRUE(m.recovering());  // two of three required successes
    f.succeed(m, 1);
    EXPECT_FALSE(m.recovering());
    EXPECT_EQ(m.rate_limit_hz(), std::nullopt);
    EXPECT_EQ(occurrences(slurp(f.history), "recovery_verified"), 1U);
    EXPECT_EQ(f.faults.open_count(), 0U);
}

TEST(RecoveryManager, BackoffDoublesAndEscalationEndsInSafeDegraded) {
    Fixture f;
    auto m = f.manager();
    f.fail(m, 2);
    f.run(m);
    f.fail(m, 1);  // verification fails: escalate
    EXPECT_EQ(m.next().kind, Directive::Kind::Hold);
    f.clock.now += 999ms;
    EXPECT_EQ(m.next().kind, Directive::Kind::Hold);
    f.clock.now += 2ms;
    EXPECT_EQ(m.next().action, RecoveryAction::RestartBackend);
    m.action_completed(false, "injected action failure");
    f.clock.now += 1999ms;
    EXPECT_EQ(m.next().kind, Directive::Kind::Hold);
    f.clock.now += 2ms;
    EXPECT_EQ(m.next().action, RecoveryAction::RestartBackend);
    m.action_completed(false, "injected action failure");
    EXPECT_EQ(f.run(m, false), RecoveryAction::RestartWorkload);
    EXPECT_TRUE(m.unavailable());
    f.fail(m, 50);  // nothing restarts again
    f.clock.now += 1h;
    EXPECT_EQ(m.next().kind, Directive::Kind::Unavailable);
    const auto history = slurp(f.history);
    EXPECT_EQ(occurrences(history, "recovery_started"), 4U);
    EXPECT_EQ(occurrences(history, "recovery_abandoned"), 1U);
    EXPECT_NE(history.find("\"resolution\":\"UNRESOLVED\""), std::string::npos);
}

TEST(RecoveryManager, VerificationTimesOutAndHealthProbeCanVeto) {
    Fixture f;
    auto m = f.manager();
    f.fail(m, 2);
    f.run(m);
    f.clock.now += std::chrono::seconds(f.spec.verify_timeout_s + 1);
    EXPECT_EQ(m.next().kind, Directive::Kind::Hold);  // escalated, backing off
    f.run(m);
    f.unhealthy = "injected: still unhealthy";
    f.succeed(m, 3);
    EXPECT_TRUE(m.recovering());
    EXPECT_NE(slurp(f.history).find("injected: still unhealthy"), std::string::npos);
}

TEST(RecoveryManager, FlappingIsCutOff) {
    Fixture f;
    f.spec.max_episodes = 2;
    auto m = f.manager();
    for (int episode = 0; episode < 2; ++episode) {
        f.fail(m, 2);
        f.run(m);
        f.succeed(m, 3);
        EXPECT_FALSE(m.unavailable());
    }
    f.fail(m, 2);
    EXPECT_TRUE(m.unavailable());
}

TEST(RecoveryManager, CriticalFaultIsNotRetried) {
    Fixture f;
    auto m = f.manager();
    f.fail(m, 1, FaultCode::ResourceControlFailure);
    EXPECT_TRUE(m.unavailable());
}

// The real ActionExecutor driving a fake backend.
enum class Behaviour { Ok, Fail, AllocFail, Hang };

struct FakeHandle : backend::IModelHandle {
    std::string id;
    const std::string& get_id() const override { return id; }
};

struct FakeEngine : backend::IBackendEngine {
    explicit FakeEngine(std::shared_ptr<std::atomic<Behaviour>> b) : behaviour(std::move(b)) {}
    std::shared_ptr<std::atomic<Behaviour>> behaviour;
    Result<std::unique_ptr<backend::IModelHandle>> load_model(const std::string& id, const std::string&) override {
        auto handle = std::make_unique<FakeHandle>();
        handle->id = id;
        return std::unique_ptr<backend::IModelHandle>(std::move(handle));
    }
    backend::BackendCapabilities get_capabilities() const override { return {}; }
    Result<uint64_t> submit(backend::InferenceRequest) override { return uint64_t{1}; }
    Result<backend::InferenceStatus> poll(uint64_t) override {
        return *behaviour == Behaviour::Hang ? backend::InferenceStatus::Running : backend::InferenceStatus::Completed;
    }
    Result<backend::InferenceResult> wait(uint64_t, std::chrono::milliseconds timeout) override {
        backend::InferenceResult result;
        const Behaviour now = *behaviour;
        result.status = now == Behaviour::Ok ? backend::InferenceStatus::Completed : backend::InferenceStatus::Failed;
        if (now == Behaviour::AllocFail) result.error = Error(ErrorCode::io_failure, "std::bad_alloc");
        if (now == Behaviour::Hang) {
            std::this_thread::sleep_for(std::min<std::chrono::milliseconds>(timeout, 100ms));
            result.status = backend::InferenceStatus::Timeout;
        }
        return result;
    }
    Result<void> cancel(uint64_t) override { return {}; }
    Result<backend::InferenceResult> get_result(uint64_t id) override { return wait(id, 0ms); }
};

struct Sensors : ISensorProvider {
    std::optional<double> read_temperature() override { return 45.0; }
    std::optional<double> read_power() override { return std::nullopt; }
    std::optional<double> read_cpu_freq() override { return 1500.0; }
    std::optional<bool> read_throttle_status() override { return false; }
    std::string get_metadata() const override { return "injected"; }
};

struct ExecutorFixture {
    fs::path dir = scratch("executor");
    std::shared_ptr<std::atomic<Behaviour>> behaviour = std::make_shared<std::atomic<Behaviour>>(Behaviour::Ok);
    std::shared_ptr<Logger> logger = std::make_shared<Logger>(LogLevel::info);
    std::shared_ptr<EventBus<DaemonEvent>> bus = std::make_shared<EventBus<DaemonEvent>>();
    std::shared_ptr<FaultManager> faults = std::make_shared<FaultManager>(logger, dir / "d.jsonl");
    QoSContract contract{};
    std::atomic<int> unavailable{0}, fatal{0}, restarts{0};
    EventBus<DaemonEvent>::Subscription subscription;
    std::shared_ptr<backend::InferenceManager> manager;
    std::shared_ptr<TelemetryEngine> telemetry;
    std::unique_ptr<ActionExecutor> executor;

    explicit ExecutorFixture(RecoverySpec spec, std::function<void(ExecutorFixture&)> on_restart = {}) {
        ::setenv("ARISE_RUN_DIR", dir.c_str(), 1);
        ::setenv("ARISE_DIAGNOSTICS_PATH", (dir / "d.jsonl").c_str(), 1);
        subscription = bus->subscribe([this](const DaemonEvent& e) {
            if (e.type == DaemonEvent::Type::WorkloadUnavailable) ++unavailable;
            if (e.type == DaemonEvent::Type::FatalError) ++fatal;
        });
        contract.constraints.min_rate = 1.0;
        contract.models = {{.id = "m", .path = "unused", .backend = "fake", .quality_score = 1.0, .input_shape = {1}}};
        contract.model_degradation_order = {"m"};
        manager = std::make_shared<backend::InferenceManager>(std::make_shared<FakeEngine>(behaviour), logger);
        EXPECT_TRUE(manager->initialize(contract));
        telemetry = std::make_shared<TelemetryEngine>(std::make_unique<Sensors>(), logger);
        telemetry->start();
        wal::StateGraph graph;
        graph.initial_state = "NOMINAL";
        graph.nodes["NOMINAL"] = {"NOMINAL", {}, {}, {}};
        auto fsm = std::make_shared<MissionFSM>(std::make_shared<EventBus<FSMEvent>>(), logger, graph);
        auto policy = std::make_shared<PolicyEngine>(contract, std::vector<ModelProfile>{{"m", 5, 1, 1, 1, 0, 0, 0}},
                                                     RCParams{0.95, 0.002, 1.25}, fsm, logger);
        executor = std::make_unique<ActionExecutor>(
            bus, std::make_shared<EventBus<InferenceEvent>>(), logger, policy, manager, telemetry, nullptr, nullptr,
            [](const ModelSpec&) -> Result<std::vector<backend::Tensor>> { return std::vector<backend::Tensor>{}; });
        ActionExecutor::RecoveryHooks hooks;
        hooks.restart_backend = [this, on_restart]() -> Result<void> {
            ++restarts;
            if (on_restart) on_restart(*this);
            return manager->reload(std::make_shared<FakeEngine>(behaviour), contract);
        };
        executor->enable_recovery(spec, faults, "w", std::move(hooks));
        EXPECT_TRUE(executor->start());
    }
    ~ExecutorFixture() {
        executor.reset();
        ::unsetenv("ARISE_RUN_DIR");
        ::unsetenv("ARISE_DIAGNOSTICS_PATH");
        fs::remove_all(dir);
    }
    template <typename P> static bool eventually(P predicate, std::chrono::seconds limit = 20s) {
        const auto deadline = std::chrono::steady_clock::now() + limit;
        while (!predicate()) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            std::this_thread::sleep_for(20ms);
        }
        return true;
    }
    std::string history() const { return slurp(dir / "d.jsonl"); }
    static RecoverySpec quick() {
        RecoverySpec spec;
        spec.failure_threshold = 2;
        spec.verify_successes = 2;
        spec.backoff_initial_ms = 50;
        spec.max_workload_restarts = 0;
        spec.inference_timeout_ms = 100;
        return spec;
    }
};

TEST(ExecutorRecovery, BackendRestartRestoresServiceAndIsVerified) {
    ExecutorFixture f(ExecutorFixture::quick(), [](ExecutorFixture& self) { *self.behaviour = Behaviour::Ok; });
    ASSERT_TRUE(f.eventually([&] { return f.executor->get_inference_count() >= 2; }));
    *f.behaviour = Behaviour::Fail;
    ASSERT_TRUE(f.eventually([&] { return f.history().find("recovery_verified") != std::string::npos; }));
    const auto count = f.executor->get_inference_count();
    EXPECT_TRUE(f.eventually([&] { return f.executor->get_inference_count() >= count + 3; }));
    EXPECT_EQ(f.restarts.load(), 1);
    EXPECT_EQ(f.fatal.load(), 0);
    EXPECT_EQ(f.unavailable.load(), 0);
}

TEST(ExecutorRecovery, ExhaustedRecoveryReportsUnavailableOnceWithoutKillingTheDaemon) {
    ExecutorFixture f(ExecutorFixture::quick());
    *f.behaviour = Behaviour::AllocFail;
    ASSERT_TRUE(f.eventually([&] { return f.unavailable.load() > 0; }));
    std::this_thread::sleep_for(500ms);
    EXPECT_EQ(f.unavailable.load(), 1);
    EXPECT_EQ(f.fatal.load(), 0);
    EXPECT_EQ(f.restarts.load(), 2);
    EXPECT_NE(f.history().find("ALLOCATION_FAILURE"), std::string::npos);
}

TEST(ExecutorRecovery, StuckRequestBlocksRestartAndStopStaysResponsive) {
    ExecutorFixture f(ExecutorFixture::quick());
    *f.behaviour = Behaviour::Hang;
    ASSERT_TRUE(f.eventually([&] { return f.history().find("recovery_abandoned") != std::string::npos; }));
    std::this_thread::sleep_for(500ms);
    EXPECT_EQ(f.restarts.load(), 0);      // never tore down a busy backend
    EXPECT_EQ(f.unavailable.load(), 0);   // nor asked for a release that would hang
    const auto begin = std::chrono::steady_clock::now();
    f.executor->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 2s);
}

TEST(ExecutorRecovery, StopDuringBackoffIsImmediate) {
    auto spec = ExecutorFixture::quick();
    spec.backoff_initial_ms = 30000;
    ExecutorFixture f(spec);
    *f.behaviour = Behaviour::Fail;
    ASSERT_TRUE(f.eventually([&] { return f.history().find("after 30000 ms") != std::string::npos; }));
    const auto begin = std::chrono::steady_clock::now();
    f.executor->stop();
    EXPECT_LT(std::chrono::steady_clock::now() - begin, 2s);
}

} // namespace
