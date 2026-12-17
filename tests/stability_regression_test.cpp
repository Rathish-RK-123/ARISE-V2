// Regression tests for runtime stability defects. Sensors are injected and the
// inference engine is mostly the simulated LlamaEngine, so these prove control
// logic, not hardware behaviour.

#include "arise/action_executor.hpp"
#include "arise/arbiter/resource_arbiter.hpp"
#include "arise/backend/llama_engine.hpp"
#include "arise/backend/onnx_engine.hpp"
#include "arise/calibration.hpp"
#include "arise/sensors/sensor_provider.hpp"
#include "arise/wal/plugin_abi.h"

#include <dlfcn.h>
#include <gtest/gtest.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>
#include <unistd.h>

using namespace arise;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path scratch(const std::string& name) {
    const auto path = fs::temp_directory_path() / ("arise-stability-" + std::to_string(::getpid()) + "-" + name);
    fs::remove_all(path);
    fs::create_directories(path);
    return path;
}

template <typename Predicate>
bool eventually(Predicate predicate, std::chrono::milliseconds limit = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(10ms);
    }
    return true;
}

struct Sensors {
    std::atomic<bool> has_temperature{true};
    std::atomic<double> temperature{45.0};
};

class FakeSensorProvider : public ISensorProvider {
public:
    explicit FakeSensorProvider(std::shared_ptr<Sensors> sensors) : sensors_(std::move(sensors)) {}
    std::optional<double> read_temperature() override {
        if (!sensors_->has_temperature) return std::nullopt;
        return sensors_->temperature.load();
    }
    std::optional<double> read_power() override { return std::nullopt; }
    std::optional<double> read_cpu_freq() override { return 1500.0; }
    std::optional<bool> read_throttle_status() override { return false; }
    std::string get_metadata() const override { return "injected"; }

private:
    std::shared_ptr<Sensors> sensors_;
};

// NOMINAL -> REDUCE_INFERENCE_FREQUENCY above 70 C.
class FakePlugin : public wal::WorkloadPlugin {
public:
    std::string plugin_name() const override { return "fake"; }
    std::vector<wal::MetricDef> declared_metrics() const override { return {}; }
    wal::StateGraph state_graph() const override {
        wal::StateTransition hot;
        hot.target_state = "REDUCE_INFERENCE_FREQUENCY";
        hot.escalation_condition = [](const wal::TelemetrySnapshot& s) { return s.at("temp_cpu") >= 70.0; };
        wal::StateGraph graph;
        graph.initial_state = "NOMINAL";
        graph.nodes["NOMINAL"] = {"NOMINAL", {hot}, {}, {}};
        graph.nodes["REDUCE_INFERENCE_FREQUENCY"] = {"REDUCE_INFERENCE_FREQUENCY", {}, {}, {}};
        return graph;
    }
    void register_actions(wal::ActionRegistry&) override {}
    void execute_action(const std::string& name, const std::any&) override {
        std::scoped_lock lock(mutex_);
        actions_.push_back(name);
    }
    std::vector<double> run_calibration_harness(const std::string&, size_t) override { return {}; }
    wal::ResourceProfile resource_profile() const override { return {}; }
    bool configure(const std::string&) override { return true; }
    std::vector<std::string> supported_telemetry_keys() const override { return {}; }
    std::map<std::string, std::string> default_qos_hints() const override { return {}; }
    std::shared_ptr<backend::IBackendEngine> create_backend(const std::string&) override { return nullptr; }

    bool saw(const std::string& name) {
        std::scoped_lock lock(mutex_);
        return std::find(actions_.begin(), actions_.end(), name) != actions_.end();
    }

private:
    std::mutex mutex_;
    std::vector<std::string> actions_;
};

struct Harness {
    std::shared_ptr<Logger> logger = std::make_shared<Logger>(LogLevel::info);
    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus = std::make_shared<EventBus<DaemonEvent>>();
    std::shared_ptr<EventBus<InferenceEvent>> inference_bus = std::make_shared<EventBus<InferenceEvent>>();
    std::shared_ptr<Sensors> sensors = std::make_shared<Sensors>();
    std::shared_ptr<FakePlugin> plugin = std::make_shared<FakePlugin>();
    QoSContract contract{};
    std::shared_ptr<backend::InferenceManager> manager;
    std::shared_ptr<TelemetryEngine> telemetry;
    std::shared_ptr<PolicyEngine> policy;

    Harness() {
        contract.constraints.min_rate = 1.0;
        contract.policy.prediction_horizon_steps = 0;
        contract.models = {{.id = "m", .path = "unused", .backend = "llama", .quality_score = 1.0, .input_shape = {1}}};
        contract.model_degradation_order = {"m"};
        manager = std::make_shared<backend::InferenceManager>(std::make_shared<backend::LlamaEngine>(), logger);
        EXPECT_TRUE(manager->initialize(contract));
        telemetry = std::make_shared<TelemetryEngine>(std::make_unique<FakeSensorProvider>(sensors), logger);
        telemetry->start();
        auto fsm = std::make_shared<MissionFSM>(std::make_shared<EventBus<FSMEvent>>(), logger, plugin->state_graph());
        const std::vector<ModelProfile> profiles{{"m", 5, 1, 1, 1, 0, 0, 0}};
        policy = std::make_shared<PolicyEngine>(contract, profiles, RCParams{0.95, 0.002, 1.25}, fsm, logger);
    }

    std::unique_ptr<ActionExecutor> executor(backend::WorkloadInputProvider provider = nullptr) {
        if (!provider) {
            provider = [](const ModelSpec&) -> Result<std::vector<backend::Tensor>> { return std::vector<backend::Tensor>{}; };
        }
        return std::make_unique<ActionExecutor>(daemon_bus, inference_bus, logger, policy, manager, telemetry,
                                                nullptr, plugin, std::move(provider));
    }
};

TEST(StabilityRegression, FatalErrorInsideExecutorLoopDoesNotJoinItself) {
    Harness h;
    std::atomic<int> fatal{0};
    auto subscription = h.daemon_bus->subscribe([&](const DaemonEvent& e) {
        if (e.type == DaemonEvent::Type::FatalError) ++fatal;
    });
    auto executor = h.executor([](const ModelSpec&) -> Result<std::vector<backend::Tensor>> {
        return Error(ErrorCode::io_failure, "input source lost");
    });
    executor->start();
    ASSERT_TRUE(eventually([&] { return fatal.load() > 0; }));
    executor->stop();
    executor.reset();
    // A self-join throws inside the loop, which published a second FatalError.
    EXPECT_EQ(fatal.load(), 1);
}

TEST(StabilityRegression, PluginDegradedStateNotifiesPluginAndLowersRate) {
    Harness h;
    auto executor = h.executor();
    executor->start();
    ASSERT_TRUE(eventually([&] { return executor->get_inference_count() >= 2; }));
    h.sensors->temperature = 58.0;
    std::this_thread::sleep_for(300ms);
    h.sensors->temperature = 71.0;
    ASSERT_TRUE(eventually([&] { return h.plugin->saw("REDUCE_INFERENCE_FREQUENCY"); }));
    std::this_thread::sleep_for(500ms);
    const auto before = executor->get_inference_count();
    std::this_thread::sleep_for(3s);
    // min_rate is 1 Hz; the nominal loop runs about 5 Hz (15 in 3 s).
    EXPECT_LE(executor->get_inference_count() - before, 5U);
}

TEST(StabilityRegression, MissingTemperatureRaisesDiagnosticRecordAndHoldsPolicy) {
    const auto dir = scratch("diag");
    const auto records = dir / "diagnostics.jsonl";
    ::setenv("ARISE_DIAGNOSTICS_PATH", records.c_str(), 1);
    ::setenv("ARISE_RUN_DIR", dir.c_str(), 1);
    {
        Harness h;
        h.sensors->has_temperature = false;
        auto executor = h.executor();
        executor->start();
        ASSERT_TRUE(eventually([&] { return fs::exists(records) && fs::file_size(records) > 0; }));
        std::this_thread::sleep_for(500ms);
        const auto before = executor->get_inference_count();
        std::this_thread::sleep_for(3s);
        EXPECT_LE(executor->get_inference_count() - before, 4U);
        EXPECT_FALSE(h.plugin->saw("REDUCE_INFERENCE_FREQUENCY"));
    }
    std::string line;
    std::ifstream(records) >> line;
    EXPECT_NE(line.find("\"fault\":\"SENSOR_UNAVAILABLE\""), std::string::npos) << line;
    EXPECT_NE(line.find("\"observed_c\":null"), std::string::npos) << line;
    ::unsetenv("ARISE_DIAGNOSTICS_PATH");
    ::unsetenv("ARISE_RUN_DIR");
    fs::remove_all(dir);
}

TEST(StabilityRegression, SensorMonitorClassifiesAndClears) {
    using diagnostics::SensorFault;
    diagnostics::ThermalSensorMonitor monitor;
    auto now = std::chrono::steady_clock::time_point{};
    const auto feed = [&](std::optional<double> value) { return monitor.observe(value, now += 200ms); };

    EXPECT_FALSE(feed(45.0));
    EXPECT_FALSE(feed(200.0));
    EXPECT_FALSE(feed(200.0));  // two bad samples are not yet a fault
    const auto raised = feed(200.0);
    ASSERT_TRUE(raised);
    EXPECT_EQ(raised->fault, SensorFault::OutOfRange);
    EXPECT_DOUBLE_EQ(raised->confidence, 0.75);
    for (int i = 0; i < 9; ++i) EXPECT_FALSE(feed(45.0));
    const auto cleared = feed(45.0);
    ASSERT_TRUE(cleared);
    EXPECT_FALSE(cleared->raised);

    feed(80.0);
    feed(80.0);
    const auto step = feed(80.0);
    ASSERT_TRUE(step);
    EXPECT_EQ(step->fault, SensorFault::ImplausibleStep);
}

TEST(StabilityRegression, ThermalZoneSelectionSkipsJetsonPlaceholderAndKeepsPi) {
    const auto read = [](const std::vector<std::pair<std::string, int>>& zones) {
        const auto root = scratch("thermal");
        for (std::size_t i = 0; i < zones.size(); ++i) {
            const auto zone = root / "class/thermal" / ("thermal_zone" + std::to_string(i));
            fs::create_directories(zone);
            std::ofstream(zone / "type") << zones[i].first;
            std::ofstream(zone / "temp") << zones[i].second;
        }
        const auto value = sensors::SysfsThermalZoneProvider(root.string()).read_temperature();
        fs::remove_all(root);
        return value;
    };
    EXPECT_EQ(read({{"AO-therm", 38000}, {"CPU-therm", 41000}, {"GPU-therm", 39000},
                    {"PMIC-Die", 100000}, {"thermal-fan-est", 90000}}), 41.0);
    EXPECT_EQ(read({{"cpu-thermal", 52000}}), 52.0);
    EXPECT_EQ(read({{"PMIC-Die", 100000}}), std::nullopt);
}

TEST(StabilityRegression, MissingReadingsAreFlaggedNotZeroMeasurements) {
    auto sensors = std::make_shared<Sensors>();
    TelemetryEngine telemetry(std::make_unique<FakeSensorProvider>(sensors), std::make_shared<Logger>(LogLevel::info));
    EXPECT_EQ(telemetry.get_latest_snapshot().sequence, 0U);
    telemetry.start();
    ASSERT_TRUE(eventually([&] { return telemetry.get_latest_snapshot().sequence > 0; }));
    EXPECT_TRUE(telemetry.get_latest_snapshot().has_temperature);
    EXPECT_FALSE(telemetry.get_latest_snapshot().has_power);
}

TEST(StabilityRegression, CalibrationCanBeCancelled) {
    QoSContract contract{};
    contract.models = {{.id = "m", .path = "unused", .backend = "x", .quality_score = 1.0, .input_shape = {1}}};
    contract.calibration.n_warmup = 0;
    contract.calibration.n_measure = 1000000;
    auto bus = std::make_shared<EventBus<DaemonEvent>>();
    std::atomic<int> fatal{0};
    auto subscription = bus->subscribe([&](const DaemonEvent& e) {
        if (e.type == DaemonEvent::Type::FatalError) ++fatal;
    });
    CalibrationModule calibration(contract, std::make_shared<Logger>(LogLevel::info), bus);
    calibration.set_inference_fn("m", [] {
        std::this_thread::sleep_for(5ms);
        return 5.0;
    });
    calibration.calibrate();
    EXPECT_FALSE(calibration.wait_for_calibration_for(50ms));
    calibration.cancel();
    EXPECT_TRUE(calibration.wait_for_calibration_for(1s));
    EXPECT_TRUE(calibration.cancelled());
    EXPECT_EQ(fatal.load(), 0);
}

TEST(StabilityRegression, FinishedInferenceRequestsAreNotRetainedForever) {
    backend::ONNXEngine engine;
    const auto model = fs::path(ARISE_SOURCE_DIR) / "models/timeseries/granite-patchtst-int8.onnx";
    auto handle = engine.load_model("m", model.string());
    ASSERT_TRUE(handle) << handle.error().what();
    std::uint64_t first = 0;
    std::uint64_t last = 0;
    for (int i = 0; i < 40; ++i) {
        backend::InferenceRequest request;
        request.model_handle = handle.value().get();  // no inputs: completes as Failed
        const auto id = engine.submit(std::move(request));
        ASSERT_TRUE(id);
        ASSERT_TRUE(engine.wait(id.value(), 30s));
        if (first == 0) first = id.value();
        last = id.value();
    }
    EXPECT_FALSE(engine.poll(first));
    EXPECT_TRUE(engine.poll(last));
}

// A lost wake-up here hangs release and SIGTERM; CTest reports it as a timeout.
TEST(StabilityRegression, EngineShutdownNeverHangs) {
    for (int i = 0; i < 2000; ++i) {
        backend::ONNXEngine onnx;
        backend::LlamaEngine llama;
    }
}

TEST(StabilityRegression, ThermalLimitOverrideCanOnlyMakeThrottlingEarlier) {
    void* library = ::dlopen(ARISE_TIMESERIES_PLUGIN, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr) << ::dlerror();
    const auto create = reinterpret_cast<ARISEPluginHandle* (*)()>(::dlsym(library, "arise_plugin_create"));
    const auto destroy = reinterpret_cast<void (*)(ARISEPluginHandle*)>(::dlsym(library, "arise_plugin_destroy"));
    using Eval = bool (*)(ARISEPluginHandle*, const char*, const char*, const CTelemetryMetric*, size_t);
    const auto escalate = reinterpret_cast<Eval>(::dlsym(library, "arise_plugin_eval_escalation"));
    const auto recover = reinterpret_cast<Eval>(::dlsym(library, "arise_plugin_eval_recovery"));
    ASSERT_TRUE(create && destroy && escalate && recover);
    auto* plugin = create();
    const auto hot = [&](double c) {
        const CTelemetryMetric metric{"temp_cpu", c};
        return escalate(plugin, "NOMINAL", "REDUCE_INFERENCE_FREQUENCY", &metric, 1);
    };
    const auto cool = [&](double c) {
        const CTelemetryMetric metric{"temp_cpu", c};
        return recover(plugin, "REDUCE_INFERENCE_FREQUENCY", "NOMINAL", &metric, 1);
    };
    ::unsetenv("ARISE_TS_THROTTLE_C");
    ::unsetenv("ARISE_TS_RECOVER_C");
    EXPECT_FALSE(hot(73.9));
    EXPECT_TRUE(hot(74.0));
    EXPECT_TRUE(cool(67.9));

    ::setenv("ARISE_TS_THROTTLE_C", "55", 1);
    EXPECT_TRUE(hot(55.0));
    EXPECT_FALSE(cool(52.0));  // default recovery point is 3 C below the limit
    EXPECT_TRUE(cool(51.9));
    ::setenv("ARISE_TS_RECOVER_C", "50", 1);
    EXPECT_FALSE(cool(50.0));

    // Raising or garbage values are ignored.
    for (const char* bad : {"90", "abc", "55x", "nan", "5"}) {
        ::setenv("ARISE_TS_THROTTLE_C", bad, 1);
        EXPECT_TRUE(hot(74.0)) << bad;
        EXPECT_FALSE(hot(73.9)) << bad;
    }
    ::unsetenv("ARISE_TS_THROTTLE_C");
    ::unsetenv("ARISE_TS_RECOVER_C");
    destroy(plugin);
    ::dlclose(library);
}

TEST(StabilityRegression, CgroupReleaseAllowsReactivation) {
    const char* root = std::getenv("ARISE_CGROUP_TEST_ROOT");
    if (root == nullptr) GTEST_SKIP() << "needs a delegated cgroup in ARISE_CGROUP_TEST_ROOT";
    for (int cycle = 0; cycle < 3; ++cycle) {
        arbiter::ResourceArbiter arbiter(std::make_unique<arbiter::CGroupManager>(
            arbiter::CgroupManagerOptions{.root_path = root}));
        arbiter::WorkloadTenant tenant;
        tenant.id = "stability";
        tenant.pid = static_cast<int>(::getpid());
        const auto registered = arbiter.register_tenant(tenant);
        ASSERT_TRUE(registered) << "cycle " << cycle << ": " << registered.error().message;
        const auto detached = arbiter.detach_process("stability", static_cast<int>(::getpid()));
        ASSERT_TRUE(detached) << "cycle " << cycle << ": " << detached.error().message;
        const auto removed = arbiter.unregister_tenant("stability");
        ASSERT_TRUE(removed) << "cycle " << cycle << ": " << removed.error().message;
    }
}

}  // namespace
