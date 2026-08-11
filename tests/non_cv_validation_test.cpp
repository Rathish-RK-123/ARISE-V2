#include <gtest/gtest.h>
#include "arise/contract.hpp"
#include "arise/policy_engine.hpp"
#include "arise/fsm.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/backend/inference_manager.hpp"
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace fs = std::filesystem;
using namespace arise;

class NonCVValidationTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::trace);
        test_dir_ = fs::current_path() / "non_cv_test_dir";
        fs::create_directories(test_dir_);

        // Copy non_cv_plugin.so into test_dir_ if compiled in build dir
        std::vector<fs::path> candidates = {
            fs::current_path() / "non_cv_plugin.so",
            fs::current_path() / "build" / "tests" / "non_cv_plugin.so",
            fs::current_path() / "build" / "non_cv_plugin.so"
        };
        for (const auto& p : candidates) {
            if (fs::exists(p)) {
                fs::copy_file(p, test_dir_ / "non_cv_plugin.so", fs::copy_options::overwrite_existing);
                break;
            }
        }
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
        for (auto& entry : fs::directory_iterator(".")) {
            auto name = entry.path().filename().string();
            if (name.starts_with("test_non_cv_") && name.ends_with(".yaml")) {
                fs::remove(entry.path());
            }
        }
    }

    std::string write_temp_yaml(const std::string& content, const std::string& name) {
        std::string path = "test_non_cv_" + name + ".yaml";
        std::ofstream f(path);
        f << content;
        f.close();
        return path;
    }

    void create_dummy_file(const std::string& path) {
        fs::create_directories(fs::path(path).parent_path());
        std::ofstream f(path);
        f << "dummy";
        f.close();
    }

    std::shared_ptr<Logger> logger_;
    fs::path test_dir_;
};

TEST_F(NonCVValidationTest, ContractParserLoadsNon3DInputShapeForTimeSeriesWorkload) {
    create_dummy_file("test_models/ts_heavy.onnx");
    create_dummy_file("test_models/ts_light.onnx");

    std::string yaml = R"(
arise_contract:
  mission: time_series_forecasting
  workload_type: TimeSeries
  version: '2.0'
  constraints:
    min_rate: 10
    max_latency_p99_ms: 100
    min_quality_score: 0.5
    max_power_w: 12.0
    max_temp_c: 78
  priority_order: [latency, power]
  models:
    - id: ts_heavy
      path: test_models/ts_heavy.onnx
      backend: onnx
      quality_score: 0.90
      input_shape: [512]
    - id: ts_light
      path: test_models/ts_light.onnx
      backend: onnx
      quality_score: 0.70
      input_shape: [512]
  degradation_steps:
    - action: switch_model
  thermal_thresholds:
    t_safe: 65
    t_warn: 70
    t_action: 74
    t_crit: 77
    t_hard: 80
    t_shutdown: 85
)";
    auto path = write_temp_yaml(yaml, "ts_contract");
    auto contract = ContractParser::parse(path);

    EXPECT_EQ(contract.mission, "time_series_forecasting");
    EXPECT_EQ(contract.workload_type, "TimeSeries");
    ASSERT_EQ(contract.models.size(), 2u);
    ASSERT_EQ(contract.models[0].input_shape.size(), 1u);
    EXPECT_EQ(contract.models[0].input_shape[0], 512);

    fs::remove_all("test_models");
}

TEST_F(NonCVValidationTest, PolicyEngineAndFSMProcessCustomTelemetryKeys) {
    QoSContract contract;
    contract.priority_order = {"power", "fps"};
    contract.model_degradation_order = {"ts_heavy", "ts_light"};
    contract.policy.prediction_horizon_steps = 10;
    contract.constraints.min_rate = 10.0;

    contract.thermal_thresholds.t_safe = 65.0;
    contract.thermal_thresholds.t_warn = 70.0;
    contract.thermal_thresholds.t_action = 74.0;
    contract.thermal_thresholds.t_crit = 77.0;
    contract.thermal_thresholds.t_hard = 80.0;
    contract.thermal_thresholds.t_shutdown = 85.0;

    std::vector<ModelProfile> profiles = {
        {"ts_heavy", 20.0, 10.0, 12.0, 15.0, 5.0, 6.0, 1000.0},
        {"ts_light", 50.0, 5.0, 6.0, 8.0, 2.0, 2.5, 500.0}
    };
    RCParams rc_params = {0.9, 1.0, 1.0};

    wal::PluginManager pm(logger_);
    pm.discover_plugins(test_dir_.string());
    auto plugin = pm.activate_plugin("TimeSeries");
    ASSERT_NE(plugin, nullptr);

    auto event_bus = std::make_shared<EventBus<FSMEvent>>();
    auto fsm = std::make_shared<MissionFSM>(event_bus, logger_, plugin->state_graph());
    auto engine = std::make_unique<PolicyEngine>(contract, profiles, rc_params, fsm);

    // Pass snapshot with domain-specific metric keys beyond temp_cpu/power_total
    wal::TelemetrySnapshot snap = {
        {"temp_cpu", 75.0},
        {"power_total", 4.5},
        {"token_latency_ms", 35.2},
        {"queue_depth", 12.0},
        {"sequence_length", 512.0}
    };

    auto decision = engine->evaluate_tick(snap);

    // 75.0C is >= T_ACTION (74.0), so FSM transitions to LIGHT_MODEL
    EXPECT_EQ(decision.state, FSMState::LIGHT_MODEL);
    EXPECT_EQ(decision.target_model_id, "ts_light");
    EXPECT_FALSE(decision.shutdown_requested);
}

TEST_F(NonCVValidationTest, PluginManagerLoadsAndActivatesNonCVPlugin) {
    wal::PluginManager pm(logger_);
    pm.discover_plugins(test_dir_.string());

    auto plugin = pm.activate_plugin("TimeSeries");
    ASSERT_NE(plugin, nullptr);

    EXPECT_EQ(plugin->plugin_name(), "TimeSeries Reference Plugin");
    EXPECT_EQ(std::string(plugin->manifest()->supported_workload_type), "TimeSeries");

    auto graph = plugin->state_graph();
    EXPECT_EQ(graph.initial_state, "NOMINAL");
    EXPECT_TRUE(graph.nodes.count("NOMINAL") > 0);
    EXPECT_TRUE(graph.nodes.count("LIGHT_MODEL") > 0);
    EXPECT_TRUE(graph.nodes.count("SHUTDOWN") > 0);
}

class DummyModelHandle : public backend::IModelHandle {
public:
    DummyModelHandle(const std::string& id) : id_(id) {}
    const std::string& get_id() const override { return id_; }
private:
    std::string id_;
};

class MockBackendEngine : public backend::IBackendEngine {
public:
    backend::BackendCapabilities get_capabilities() const override { return {}; }
    Result<std::unique_ptr<backend::IModelHandle>> load_model(const std::string& model_id, const std::string& /*model_path*/) override {
        return Result<std::unique_ptr<backend::IModelHandle>>(std::make_unique<DummyModelHandle>(model_id));
    }
    Result<uint64_t> submit(backend::InferenceRequest /*request*/) override { return 1u; }
    Result<backend::InferenceStatus> poll(uint64_t /*request_id*/) override { return backend::InferenceStatus::Completed; }
    Result<backend::InferenceResult> wait(uint64_t /*request_id*/, std::chrono::milliseconds /*timeout*/) override { return backend::InferenceResult{}; }
    Result<void> cancel(uint64_t /*request_id*/) override { return {}; }
    Result<backend::InferenceResult> get_result(uint64_t /*request_id*/) override { return backend::InferenceResult{}; }
};

TEST_F(NonCVValidationTest, InferenceManagerProvidesGenericModelSpec) {
    create_dummy_file("test_models/llm_heavy.onnx");

    std::string yaml = R"(
arise_contract:
  mission: llm_inference
  workload_type: LLM
  version: '2.0'
  constraints:
    min_rate: 5
    max_latency_p99_ms: 200
    min_quality_score: 0.8
    max_power_w: 15.0
    max_temp_c: 78
  priority_order: [latency, power]
  models:
    - id: llm_heavy
      path: test_models/llm_heavy.onnx
      backend: mock
      quality_score: 0.95
      input_shape: [1, 128]
  degradation_steps:
    - action: switch_model
  thermal_thresholds:
    t_safe: 65
    t_warn: 70
    t_action: 74
    t_crit: 77
    t_hard: 80
    t_shutdown: 85
)";
    auto path = write_temp_yaml(yaml, "llm_contract");
    auto contract = ContractParser::parse(path);

    auto backend_engine = std::make_shared<MockBackendEngine>();
    backend::InferenceManager im(backend_engine, logger_);
    auto init_res = im.initialize(contract);
    ASSERT_TRUE(bool(init_res));

    auto spec_opt = im.get_model_spec("llm_heavy");
    ASSERT_TRUE(spec_opt.has_value());
    EXPECT_EQ(spec_opt->id, "llm_heavy");
    ASSERT_EQ(spec_opt->input_shape.size(), 2u);
    EXPECT_EQ(spec_opt->input_shape[0], 1);
    EXPECT_EQ(spec_opt->input_shape[1], 128);

    fs::remove_all("test_models");
}
