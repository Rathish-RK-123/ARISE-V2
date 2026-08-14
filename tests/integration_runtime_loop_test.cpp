#include <gtest/gtest.h>
#include "arise/contract.hpp"
#include "arise/telemetry.hpp"
#include "arise/fsm.hpp"
#include "arise/policy_engine.hpp"
#include "arise/action_executor.hpp"
#include "arise/backend/inference_manager.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/sensors/sensor_provider.hpp"
#include "arise/backend/onnx_engine.hpp"

#include <filesystem>
#include <memory>
#include <vector>
#include <atomic>
#include <thread>
#include <chrono>
#include <mutex>

namespace fs = std::filesystem;
using namespace arise;

class MockInjectableSensorProvider : public ISensorProvider {
public:
    void set_temp(double t) { temp_.store(t); }
    void set_power(double p) { power_.store(p); }

    std::optional<double> read_temperature() override { return temp_.load(); }
    std::optional<double> read_power() override { return power_.load(); }
    std::optional<double> read_cpu_freq() override { return 1500.0; }
    std::optional<bool> read_throttle_status() override { return false; }
    std::string get_metadata() const override { return "MockInjectableSensorProvider"; }

private:
    std::atomic<double> temp_{45.0};
    std::atomic<double> power_{5.0};
};

class IntegrationRuntimeLoopTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<Logger>(LogLevel::trace);
        daemon_bus_ = std::make_shared<EventBus<DaemonEvent>>();
        inference_bus_ = std::make_shared<EventBus<InferenceEvent>>();
        
        std::vector<fs::path> plugin_candidates = {
            fs::current_path(),
            fs::current_path() / "build",
            fs::current_path().parent_path(),
            fs::current_path().parent_path() / "build",
            fs::current_path().parent_path().parent_path(),
            fs::current_path().parent_path().parent_path() / "build"
        };
        plugin_dir_ = fs::current_path();
        for (const auto& dir : plugin_candidates) {
            if (fs::exists(dir / "arise_plugin_cv.so") || fs::exists(dir / "libarise_plugin_cv.so")) {
                plugin_dir_ = dir;
                break;
            }
        }
    }

    std::shared_ptr<Logger> logger_;
    std::shared_ptr<EventBus<DaemonEvent>> daemon_bus_;
    std::shared_ptr<EventBus<InferenceEvent>> inference_bus_;
    fs::path plugin_dir_;
};

TEST_F(IntegrationRuntimeLoopTest, ContinuousInferenceLoopExecutesAndAdapts) {
    std::vector<fs::path> yaml_candidates = {
        "arise.yaml",
        "../arise.yaml",
        "../../arise.yaml",
        fs::current_path() / "arise.yaml",
        fs::current_path().parent_path() / "arise.yaml",
        fs::current_path().parent_path().parent_path() / "arise.yaml"
    };
    fs::path yaml_path;
    for (const auto& p : yaml_candidates) {
        if (fs::exists(p)) {
            yaml_path = p;
            break;
        }
    }
    ASSERT_FALSE(yaml_path.empty()) << "arise.yaml must exist in repository root";
    auto contract = ContractParser::parse(yaml_path.string());

    // Adjust model paths if executing from build directory
    fs::path root_dir = yaml_path.parent_path();
    for (auto& m : contract.models) {
        if (!fs::exists(m.path) && fs::exists(root_dir / m.path)) {
            m.path = (root_dir / m.path).string();
        }
    }

    // Adjust policy control interval for fast integration testing
    contract.policy.control_interval_ms = 50;

    wal::PluginManager pm(logger_);
    pm.discover_plugins(plugin_dir_.string());
    
    auto plugin = pm.activate_plugin(contract.workload_type);
    ASSERT_NE(plugin, nullptr) << "Failed to activate plugin for workload: " << contract.workload_type;

    auto backend_engine = plugin->create_backend(contract.models.front().backend);
    ASSERT_NE(backend_engine, nullptr) << "Failed to create backend engine";

    auto inference_manager = std::make_shared<backend::InferenceManager>(backend_engine, logger_);
    auto init_res = inference_manager->initialize(contract);
    ASSERT_TRUE(bool(init_res)) << "InferenceManager initialize failed: " << init_res.error().what();

    auto mock_sensor = std::make_unique<MockInjectableSensorProvider>();
    auto* sensor_ptr = mock_sensor.get();
    
    auto telemetry = std::make_shared<TelemetryEngine>(std::move(mock_sensor), logger_);
    telemetry->start();

    // Calibration profiles matching contract
    std::vector<ModelProfile> profiles = {
        {"heavy", 40.0, 10.0, 15.0, 25.0, 5.0, 6.0, 1000.0},
        {"medium", 150.0, 5.0, 8.0, 10.0, 3.0, 3.5, 500.0},
        {"light", 500.0, 2.0, 3.0, 4.0, 1.5, 2.0, 200.0}
    };
    RCParams rc_params = {0.9, 1.0, 1.0};

    auto fsm_bus = std::make_shared<EventBus<FSMEvent>>();
    auto fsm = std::make_shared<MissionFSM>(fsm_bus, logger_, plugin->state_graph());
    auto policy_engine = std::make_shared<PolicyEngine>(contract, profiles, rc_params, fsm);

    std::mutex events_mutex;
    std::vector<InferenceEvent> received_events;

    auto sub = inference_bus_->subscribe([&](const InferenceEvent& evt) {
        std::lock_guard<std::mutex> lock(events_mutex);
        received_events.push_back(evt);
    });

    ActionExecutor executor(daemon_bus_, inference_bus_, logger_, policy_engine, inference_manager, telemetry, nullptr, plugin);
    executor.start();

    // 1. Phase 1: Nominal Execution (Temp = 45.0C)
    sensor_ptr->set_temp(45.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    {
        std::lock_guard<std::mutex> lock(events_mutex);
        ASSERT_FALSE(received_events.empty()) << "Expected inference events in nominal state";
        EXPECT_EQ(inference_manager->get_active_model_id(), "heavy");
        EXPECT_EQ(received_events.back().state, "NOMINAL");
        EXPECT_GT(received_events.back().latency_ms, 0.0);
        EXPECT_GT(executor.get_inference_count(), 0u);
    }

    // 2. Phase 2: Thermal Adaptation (Temp = 75.0C >= T_ACTION 74.0C)
    sensor_ptr->set_temp(75.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    {
        std::lock_guard<std::mutex> lock(events_mutex);
        EXPECT_EQ(inference_manager->get_active_model_id(), "light");
        EXPECT_EQ(received_events.back().state, "LIGHT_MODEL");
    }

    // 3. Phase 3: Critical Thermal Adaptation (Temp = 82.0C >= T_EMERGENCY 80.0C)
    sensor_ptr->set_temp(82.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(600));

    {
        std::lock_guard<std::mutex> lock(events_mutex);
        EXPECT_EQ(received_events.back().state, "EMERGENCY");
    }

    // 4. Phase 4: Cool-down and Recovery (Temp = 45.0C)
    sensor_ptr->set_temp(45.0);
    std::this_thread::sleep_for(std::chrono::milliseconds(2000));

    executor.stop();
    telemetry->stop();

    {
        std::lock_guard<std::mutex> lock(events_mutex);
        uint64_t total_inferences = executor.get_inference_count();
        EXPECT_GE(total_inferences, 8u) << "Expected continuous execution of 8+ inferences";
        EXPECT_EQ(received_events.back().backend, "ONNX");
    }
}

TEST_F(IntegrationRuntimeLoopTest, ZeroMockEndToEndRealHardwareSensorsAndONNXInference) {
    // 1. Real Hardware Telemetry Discovery
    auto universal_sensor = std::make_unique<sensors::UniversalSensorProvider>();
    std::string metadata = universal_sensor->get_metadata();
    EXPECT_FALSE(metadata.empty());
    
    auto telemetry = std::make_shared<TelemetryEngine>(std::move(universal_sensor), logger_);
    telemetry->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    
    auto snapshot = telemetry->get_latest_snapshot();
    EXPECT_FALSE(snapshot.source_metadata.empty());
    telemetry->stop();

    // 2. Real FSM Mission Transition
    auto fsm_bus = std::make_shared<EventBus<FSMEvent>>();
    wal::StateGraph state_graph;
    state_graph.initial_state = "NOMINAL";
    state_graph.nodes["NOMINAL"] = wal::StateNode{};
    MissionFSM fsm(fsm_bus, logger_, state_graph);
    EXPECT_EQ(fsm.current_state(), "NOMINAL");

    // 3. Real ONNX Runtime Inference Execution
    std::string model_path = "tests/fixtures/tiny_add.onnx";
    if (!fs::exists(model_path)) {
        model_path = "../tests/fixtures/tiny_add.onnx";
    }
    if (!fs::exists(model_path)) {
        model_path = "../../tests/fixtures/tiny_add.onnx";
    }
    ASSERT_TRUE(fs::exists(model_path)) << "tiny_add.onnx must exist for zero-mock test";

    backend::ONNXEngine engine;
    auto model_res = engine.load_model("tiny_add", model_path);
    ASSERT_TRUE(bool(model_res)) << "Failed to load tiny_add.onnx: " << model_res.error().what();
    auto handle = std::move(model_res.value());
    ASSERT_NE(handle.get(), nullptr);

    std::vector<float> input_vals = {10.0f, 20.0f, 30.0f};
    backend::Tensor in_t;
    in_t.name = "X";
    in_t.shape = {1, 3};
    in_t.data_type = backend::DataType::Float32;
    in_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(input_vals.data()), input_vals.size() * sizeof(float));

    backend::InferenceRequest req;
    req.model_handle = handle.get();
    req.model_id = handle->get_id();
    req.inputs = {in_t};

    auto submit_res = engine.submit(std::move(req));
    ASSERT_TRUE(bool(submit_res));

    auto wait_res = engine.wait(submit_res.value(), std::chrono::seconds(5));
    ASSERT_TRUE(bool(wait_res));
    
    const auto& result = wait_res.value();
    EXPECT_EQ(result.status, backend::InferenceStatus::Completed);
    ASSERT_FALSE(result.outputs.empty());
    
    const auto& out_tensor = result.outputs[0];
    EXPECT_EQ(out_tensor.name, "Y");
    EXPECT_EQ(out_tensor.shape, (std::vector<int64_t>{1, 3}));

#ifdef HAS_ONNX
    // Prove real execution: Y = X + [1.0, 2.0, 3.0] => [11.0, 22.0, 33.0]
    ASSERT_EQ(out_tensor.data.size_bytes(), 3 * sizeof(float));
    const float* out_data = reinterpret_cast<const float*>(out_tensor.data.data());
    EXPECT_FLOAT_EQ(out_data[0], 11.0f);
    EXPECT_FLOAT_EQ(out_data[1], 22.0f);
    EXPECT_FLOAT_EQ(out_data[2], 33.0f);
#endif
}


