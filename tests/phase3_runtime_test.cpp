#include <gtest/gtest.h>

#include "arise/backend/backend_registry.hpp"
#include "arise/backend/onnx_engine.hpp"
#include "arise/hardware/accelerator_inventory.hpp"
#include "arise/linux_sensor_provider.hpp"
#include "arise/runtime.hpp"
#include "arise/thermal_predictor.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace arise {
namespace {

std::shared_ptr<Logger> phase3_logger() {
    static const auto logger = std::make_shared<Logger>(LogLevel::error);
    return logger;
}

fs::path source_path(const fs::path& relative) {
    return fs::path(ARISE_SOURCE_DIR) / relative;
}

bool wait_until(const std::function<bool()>& predicate, const std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return predicate();
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored_pages = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored_pages >> resident_pages)) return 0;
    return resident_pages * 4U;
}

size_t process_entry_count(const fs::path& path) {
    std::error_code ec;
    fs::directory_iterator begin(path, ec);
    if (ec) return 0;
    return static_cast<size_t>(std::distance(begin, fs::directory_iterator{}));
}

backend::Tensor source_derived_go1_input() {
    std::ifstream input(source_path("tests/fixtures/rl_go1_velocity_states.csv"));
    std::string line;
    std::array<float, 48> values{};
    bool found = false;
    while (std::getline(input, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream row(line);
        std::string item;
        size_t column = 0;
        while (std::getline(row, item, ',')) {
            if (column == values.size()) break;
            values[column++] = std::stof(item);
        }
        if (column == values.size()) found = true;
        break;
    }
    if (!found) return {};

    auto bytes = std::make_shared<std::vector<uint8_t>>(values.size() * sizeof(float));
    std::memcpy(bytes->data(), values.data(), bytes->size());
    backend::Tensor tensor;
    tensor.name = "obs";
    tensor.shape = {1, static_cast<int64_t>(values.size())};
    tensor.data_type = backend::DataType::Float32;
    tensor.data = std::span<uint8_t>(bytes->data(), bytes->size());
    tensor.owning_buffer = std::move(bytes);
    return tensor;
}

class RuntimeThread final {
public:
    explicit RuntimeThread(Runtime& runtime) : runtime_(runtime), thread_([this] { result_ = runtime_.Start(); }) {}

    ~RuntimeThread() {
        runtime_.Stop();
        if (thread_.joinable()) thread_.join();
    }

    Status join() {
        runtime_.Stop();
        if (thread_.joinable()) thread_.join();
        return result_;
    }

private:
    Runtime& runtime_;
    std::thread thread_;
    Status result_{Status::Error};
};

class CountingLoadBackend final : public backend::IBackendEngine {
public:
    explicit CountingLoadBackend(std::atomic<size_t>& load_calls) : load_calls_(load_calls) {}

    Result<std::unique_ptr<backend::IModelHandle>> load_model(const std::string&, const std::string&) override {
        ++load_calls_;
        return Error(ErrorCode::init_failure, "counting backend deliberately rejects activation");
    }
    backend::BackendCapabilities get_capabilities() const override { return {}; }
    Result<uint64_t> submit(backend::InferenceRequest) override {
        return Error(ErrorCode::unavailable, "counting backend has no active model");
    }
    Result<backend::InferenceStatus> poll(uint64_t) override {
        return Error(ErrorCode::not_found, "request is not available");
    }
    Result<backend::InferenceResult> wait(uint64_t, std::chrono::milliseconds) override {
        return Error(ErrorCode::not_found, "request is not available");
    }
    Result<void> cancel(uint64_t) override { return Error(ErrorCode::not_found, "request is not available"); }
    Result<backend::InferenceResult> get_result(uint64_t) override {
        return Error(ErrorCode::not_found, "request is not available");
    }

private:
    std::atomic<size_t>& load_calls_;
};

struct LifecycleCounters {
    std::atomic<size_t> model_loads{0};
    std::atomic<size_t> model_destructions{0};
    std::atomic<size_t> engine_destructions{0};
};

class LifecycleModel final : public backend::IModelHandle {
public:
    LifecycleModel(std::string id, std::shared_ptr<LifecycleCounters> counters)
        : id_(std::move(id)), counters_(std::move(counters)) {}
    ~LifecycleModel() override { ++counters_->model_destructions; }
    const std::string& get_id() const override { return id_; }

private:
    std::string id_;
    std::shared_ptr<LifecycleCounters> counters_;
};

class LifecycleBackend final : public backend::IBackendEngine {
public:
    explicit LifecycleBackend(std::shared_ptr<LifecycleCounters> counters) : counters_(std::move(counters)) {}
    ~LifecycleBackend() override { ++counters_->engine_destructions; }

    Result<std::unique_ptr<backend::IModelHandle>> load_model(const std::string& id, const std::string&) override {
        ++counters_->model_loads;
        std::unique_ptr<backend::IModelHandle> handle = std::make_unique<LifecycleModel>(id, counters_);
        return handle;
    }
    backend::BackendCapabilities get_capabilities() const override { return {}; }
    Result<uint64_t> submit(backend::InferenceRequest) override { return next_request_id_++; }
    Result<backend::InferenceStatus> poll(uint64_t) override { return backend::InferenceStatus::Completed; }
    Result<backend::InferenceResult> wait(uint64_t request_id, std::chrono::milliseconds) override {
        backend::InferenceResult result;
        result.request_id = request_id;
        result.status = backend::InferenceStatus::Completed;
        result.latency_ms = 1.0;
        return result;
    }
    Result<void> cancel(uint64_t) override { return {}; }
    Result<backend::InferenceResult> get_result(uint64_t request_id) override {
        return wait(request_id, std::chrono::milliseconds{0});
    }

private:
    std::shared_ptr<LifecycleCounters> counters_;
    uint64_t next_request_id_{1};
};

class RuntimePhase3Test : public ::testing::Test {
protected:
    void SetUp() override {
        const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        root_ = fs::temp_directory_path() / ("arise_phase3_runtime_" + unique);
        ASSERT_TRUE(fs::create_directories(root_));
        write_file("class/thermal/thermal_zone0/type", "x86_pkg_temp\n");
        set_temperature(30.0);
        write_file("class/hwmon/hwmon0/name", "arise-test\n");
        write_file("class/hwmon/hwmon0/power1_input", "5000000\n");
        contract_path_ = root_ / "generic_policy_contract.yaml";
        write_contract("onnx@cpu");
    }

    void TearDown() override {
        std::error_code error;
        fs::remove_all(root_, error);
    }

    void write_file(const fs::path& relative, const std::string& value) const {
        const fs::path path = root_ / relative;
        fs::create_directories(path.parent_path());
        std::ofstream output(path, std::ios::trunc);
        ASSERT_TRUE(output.is_open()) << path;
        output << value;
    }

    void set_temperature(const double temperature_c) const {
        const auto milli_celsius = static_cast<long long>(std::llround(temperature_c * 1000.0));
        const fs::path path = root_ / "class/thermal/thermal_zone0/temp";
        const fs::path replacement = path.string() + ".next";
        {
            std::ofstream output(replacement, std::ios::trunc);
            ASSERT_TRUE(output.is_open()) << replacement;
            output << milli_celsius << '\n';
        }
        std::error_code error;
        fs::rename(replacement, path, error);
        ASSERT_FALSE(error) << error.message();
    }

    void remove_temperature_sensor() const {
        std::error_code error;
        EXPECT_TRUE(fs::remove(root_ / "class/thermal/thermal_zone0/temp", error));
        EXPECT_FALSE(error);
    }

    void write_contract(const std::string& backend_selector) const {
        const auto model = source_path("models/rl/go1-velocity-ppo.onnx");
        ASSERT_TRUE(fs::is_regular_file(model));
        std::ofstream contract(contract_path_, std::ios::trunc);
        ASSERT_TRUE(contract.is_open());
        contract << "arise_contract:\n"
                 << "  mission: generic_adaptive_policy\n"
                 << "  version: '3.0'\n"
                 << "  workload_type: GenericPolicy\n"
                 << "  constraints:\n"
                 << "    min_rate: 10.0\n"
                 << "    max_latency_p99_ms: 1000.0\n"
                 << "    min_quality_score: 0.1\n"
                 << "    max_power_w: 10.0\n"
                 << "    max_temp_c: 59.0\n"
                 << "  priority_order: [latency, quality, power]\n"
                 << "  model_degradation_order: [policy_nominal, policy_reduced]\n"
                 << "  models:\n"
                 << "    - id: policy_nominal\n"
                 << "      path: " << model.string() << "\n"
                 << "      backend: " << backend_selector << "\n"
                 << "      quality_score: 0.9\n"
                 << "      input_shape: [1, 48]\n"
                 << "    - id: policy_reduced\n"
                 << "      path: " << model.string() << "\n"
                 << "      backend: " << backend_selector << "\n"
                 << "      quality_score: 0.8\n"
                 << "      input_shape: [1, 48]\n"
                 << "  degradation_steps:\n"
                 << "    - action: switch_model\n"
                 << "    - action: reduce_fps\n"
                 << "  thermal_thresholds:\n"
                 << "    t_safe: 35.0\n"
                 << "    t_warn: 40.0\n"
                 << "    t_action: 50.0\n"
                 << "    t_crit: 55.0\n"
                 << "    t_hard: 60.0\n"
                 << "    t_shutdown: 65.0\n"
                 << "  calibration:\n"
                 << "    n_warmup: 1\n"
                 << "    n_measure: 2\n"
                 << "    thermal_test_duration_s: 1\n"
                 << "  policy:\n"
                 << "    control_interval_ms: 25\n"
                 << "    prediction_horizon_steps: 1\n"
                 << "  safety:\n"
                 << "    hardware_trip_c: 65.0\n"
                 << "    register_kernel_trip: false\n"
                 << "  contract_infeasible_policy: warn_and_use_lightest\n";
    }

    RuntimeDependencies runtime_dependencies(const bool include_input_provider = true) const {
        RuntimeDependencies dependencies;
        dependencies.sensor_provider = std::make_unique<LinuxSensorProvider>(root_.string());
        dependencies.logger = phase3_logger();
        if (include_input_provider) {
            dependencies.calibration_input_provider = [](const ModelSpec& spec) -> Result<std::vector<backend::Tensor>> {
                if (spec.input_shape != std::vector<int>{1, 48}) {
                    return Error(ErrorCode::invalid_input, "test provider only accepts the source-derived Go1 shape");
                }
                auto tensor = source_derived_go1_input();
                if (!tensor.owning_buffer) return Error(ErrorCode::io_failure, "Go1 state fixture could not be read");
                return std::vector<backend::Tensor>{std::move(tensor)};
            };
        }
        return dependencies;
    }

    QoSStatus status_of(Runtime& runtime) const {
        QoSStatus status;
        EXPECT_EQ(runtime.GetStatus(&status), Status::Ok);
        return status;
    }

    fs::path root_;
    fs::path contract_path_;
};

TEST(BackendRegistryPhase3Test, ParsesExactTargetsAndCreatesOnlyRegisteredRealBackends) {
    const auto cpu = backend::parse_backend_selection("OnNx@CPU");
    ASSERT_TRUE(cpu);
    EXPECT_EQ(cpu.value().backend_name, "onnx");
    EXPECT_EQ(cpu.value().target, backend::ExecutionTarget::Cpu);
    EXPECT_FALSE(backend::parse_backend_selection("onnx@cuda"));

    backend::BackendRegistry registry;
    ASSERT_TRUE(registry.register_factory("onnx", backend::ExecutionTarget::Cpu, [] {
        return std::shared_ptr<backend::IBackendEngine>(std::make_shared<backend::ONNXEngine>());
    }));
    EXPECT_FALSE(registry.register_factory("ONNX", backend::ExecutionTarget::Cpu, [] {
        return std::shared_ptr<backend::IBackendEngine>(std::make_shared<backend::ONNXEngine>());
    }));
    const auto engine = registry.create(cpu.value());
    ASSERT_TRUE(engine);
    EXPECT_TRUE(engine.value()->get_capabilities().supports_async);
    const auto unavailable = registry.create({"onnx", backend::ExecutionTarget::Npu});
    ASSERT_FALSE(unavailable);
    EXPECT_EQ(unavailable.error().code(), ErrorCode::unavailable);
}

TEST(HardwareInventoryPhase3Test, DiscoversLinuxInventoryWithoutClaimingExecutionSupport) {
    const auto root = fs::temp_directory_path() /
                      ("arise_phase3_inventory_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ASSERT_TRUE(fs::create_directories(root / "devices/system/cpu"));
    ASSERT_TRUE(fs::create_directories(root / "class/drm/card0/device"));
    ASSERT_TRUE(fs::create_directories(root / "class/accel/accel0/device"));
    ASSERT_TRUE(fs::create_directories(root / "bus/platform/devices/neural-processor0"));
    {
        std::ofstream(root / "class/drm/card0/device/vendor") << "0x1234\n";
        std::ofstream(root / "class/accel/accel0/device/vendor") << "0xabcd\n";
        std::ofstream(root / "bus/platform/devices/neural-processor0/vendor") << "vendor-test\n";
    }

    const auto inventory = hardware::LinuxAcceleratorInventory::discover(root);
    EXPECT_GE(inventory.size(), 4U);
    EXPECT_TRUE(std::any_of(inventory.begin(), inventory.end(), [](const hardware::AcceleratorInfo& item) {
        return item.kind == hardware::AcceleratorKind::Cpu;
    }));
    EXPECT_TRUE(std::any_of(inventory.begin(), inventory.end(), [](const hardware::AcceleratorInfo& item) {
        return item.kind == hardware::AcceleratorKind::Gpu && item.vendor == "0x1234";
    }));
    EXPECT_TRUE(std::all_of(inventory.begin(), inventory.end(), [](const hardware::AcceleratorInfo& item) {
        return !item.execution_verified;
    }));
    std::error_code error;
    fs::remove_all(root, error);
    EXPECT_FALSE(error);
}

TEST(ThermalPredictorPhase3Test, FitsRlsModelUsesConservativeFallbackAndSupportsConcurrentReaders) {
    RlsThermalPredictor predictor;
    EXPECT_DOUBLE_EQ(predictor.predict(30.0, 5.0, 1), 35.0);
    EXPECT_FALSE(predictor.update(std::numeric_limits<double>::quiet_NaN(), 5.0));

    double temperature = 30.0;
    double power = 4.0;
    for (size_t sample = 0; sample < 120; ++sample) {
        ASSERT_TRUE(predictor.update(temperature, power));
        temperature = 0.92 * temperature + 0.40 * power + 1.2;
        power = 4.0 + static_cast<double>(sample % 5U);
    }
    const double expected_next = 0.92 * temperature + 0.40 * power + 1.2;
    EXPECT_NEAR(predictor.predict(temperature, power, 1), expected_next, 0.6);
    EXPECT_GE(predictor.snapshot().observation_count, 120U);

    std::vector<std::thread> readers;
    for (size_t thread_index = 0; thread_index < 4; ++thread_index) {
        readers.emplace_back([&predictor, thread_index] {
            for (size_t sample = 0; sample < 100; ++sample) {
                const double temp = 35.0 + static_cast<double>((sample + thread_index) % 4U);
                const double power_w = 4.0 + static_cast<double>(thread_index);
                EXPECT_TRUE(predictor.update(temp, power_w));
                EXPECT_TRUE(std::isfinite(predictor.predict(temp, power_w, 1)));
            }
        });
    }
    for (auto& reader : readers) reader.join();
    EXPECT_GE(predictor.snapshot().observation_count, 520U);
}

TEST_F(RuntimePhase3Test, RequiresRealInputProviderAndRejectsUnverifiedAcceleratorSelection) {
    Runtime missing_input(runtime_dependencies(false));
    ASSERT_EQ(missing_input.Initialize(contract_path_.string()), Status::Ok);
    EXPECT_EQ(missing_input.Recalibrate(), Status::Error);
    EXPECT_NE(missing_input.LastError().find("real input provider"), std::string::npos);

    write_contract("onnx@npu");
    Runtime unsupported_target(runtime_dependencies());
    EXPECT_EQ(unsupported_target.Initialize(contract_path_.string()), Status::Error);
    EXPECT_NE(unsupported_target.LastError().find("onnx@npu"), std::string::npos);
}

TEST_F(RuntimePhase3Test, InitializeArmsWithoutLoadingWeightsUntilExplicitActivation) {
    std::atomic<size_t> load_calls{0};
    auto registry = std::make_shared<backend::BackendRegistry>();
    ASSERT_TRUE(registry->register_factory("counting", backend::ExecutionTarget::Cpu, [&load_calls] {
        return std::shared_ptr<backend::IBackendEngine>(std::make_shared<CountingLoadBackend>(load_calls));
    }));

    write_contract("counting@cpu");
    auto dependencies = runtime_dependencies();
    dependencies.backend_registry = registry;
    Runtime runtime(std::move(dependencies));

    ASSERT_EQ(runtime.Initialize(contract_path_.string()), Status::Ok);
    EXPECT_EQ(load_calls.load(), 0U) << "Initialize must only arm validated model paths";

    EXPECT_EQ(runtime.Recalibrate(), Status::Error);
    EXPECT_EQ(load_calls.load(), 1U) << "the first weight load is permitted only by explicit activation";
}

TEST_F(RuntimePhase3Test, StopReleasesActiveModelsAndWorkersBeforeRearming) {
    const auto counters = std::make_shared<LifecycleCounters>();
    auto registry = std::make_shared<backend::BackendRegistry>();
    ASSERT_TRUE(registry->register_factory("lifecycle", backend::ExecutionTarget::Cpu, [counters] {
        return std::shared_ptr<backend::IBackendEngine>(std::make_shared<LifecycleBackend>(counters));
    }));

    write_contract("lifecycle@cpu");
    auto dependencies = runtime_dependencies();
    dependencies.backend_registry = registry;
    Runtime runtime(std::move(dependencies));

    ASSERT_EQ(runtime.Initialize(contract_path_.string()), Status::Ok);
    EXPECT_EQ(counters->model_loads.load(), 0U);
    ASSERT_EQ(runtime.Recalibrate(), Status::Ok);
    EXPECT_EQ(counters->model_loads.load(), 2U);
    EXPECT_EQ(counters->model_destructions.load(), 0U);
    EXPECT_EQ(counters->engine_destructions.load(), 0U);

    ASSERT_EQ(runtime.Stop(), Status::Ok);
    EXPECT_EQ(counters->model_destructions.load(), 2U) << "model handles must unload before the backend";
    EXPECT_EQ(counters->engine_destructions.load(), 1U) << "the backend worker must be destroyed after handles";
    const auto released = status_of(runtime);
    EXPECT_FALSE(released.calibration_complete);
    EXPECT_TRUE(released.active_model_id.empty());
    EXPECT_TRUE(released.active_backend.empty());

    ASSERT_EQ(runtime.Recalibrate(), Status::Ok) << "ARMED runtime must reactivate cleanly";
    EXPECT_EQ(counters->model_loads.load(), 4U);
    ASSERT_EQ(runtime.Stop(), Status::Ok);
    EXPECT_EQ(counters->model_destructions.load(), 4U);
    EXPECT_EQ(counters->engine_destructions.load(), 2U);
}

TEST_F(RuntimePhase3Test, CalibratesRealOnnxControlsWithoutBlockingRecoversAndFailsSafe) {
    Runtime runtime(runtime_dependencies());
    ASSERT_EQ(runtime.Initialize(contract_path_.string()), Status::Ok);
    const auto registrations = runtime.RegisteredBackends();
    EXPECT_TRUE(std::any_of(registrations.begin(), registrations.end(),
                            [](const backend::RegisteredBackend& item) {
                                return item.backend_name == "onnx" && item.target == backend::ExecutionTarget::Cpu;
                            }));
    ASSERT_EQ(runtime.Recalibrate(), Status::Ok);
    std::string report;
    ASSERT_EQ(runtime.GetCalibrationReport(&report), Status::Ok);
    EXPECT_NE(report.find("\"calibration_complete\":true"), std::string::npos);
    EXPECT_NE(report.find("\"model_id\":\"policy_nominal\""), std::string::npos);

    std::atomic<uint64_t> thermal_events{0};
    ASSERT_EQ(runtime.RegisterCallback(EventType::ThermalWarning, [&thermal_events](const QoSStatus&) {
        thermal_events.fetch_add(1, std::memory_order_relaxed);
        // A slow external observer must run on the callback dispatcher, not
        // on the control-loop thread that protects thermal response time.
        std::this_thread::sleep_for(350ms);
    }), Status::Ok);
    RuntimeThread runner(runtime);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).current_state == FSMState::NOMINAL; }, 2s));

    set_temperature(45.0);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).current_state == FSMState::MODEL_ADAPTED; }, 2s));
    EXPECT_EQ(status_of(runtime).active_model_id, "policy_reduced");

    set_temperature(30.0);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).current_state == FSMState::NOMINAL; }, 12s));
    EXPECT_EQ(status_of(runtime).active_model_id, "policy_nominal");

    const auto heating_started = std::chrono::steady_clock::now();
    set_temperature(56.0);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).current_state == FSMState::RATE_REDUCED; }, 1s));
    const auto heating_elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - heating_started).count();
    EXPECT_LT(heating_elapsed, 200.0);
    EXPECT_EQ(status_of(runtime).active_model_id, "policy_reduced");
    EXPECT_EQ(status_of(runtime).current_rate_hz, 10.0);
    EXPECT_GT(thermal_events.load(std::memory_order_relaxed), 0U);

    const auto status_start = std::chrono::steady_clock::now();
    const auto status = status_of(runtime);
    const auto status_elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - status_start).count();
    EXPECT_LT(status_elapsed, 200.0);
    EXPECT_TRUE(status.telemetry_healthy);

    auto first = runtime.Submit({source_derived_go1_input()});
    ASSERT_TRUE(first);
    auto rate_limited = runtime.Submit({source_derived_go1_input()});
    ASSERT_FALSE(rate_limited);
    EXPECT_EQ(rate_limited.error().code(), ErrorCode::resource_exhaustion);
    const auto result = runtime.Wait(first.value(), 10s);
    ASSERT_TRUE(result);
    ASSERT_EQ(result.value().status, backend::InferenceStatus::Completed);
    ASSERT_EQ(result.value().outputs.size(), 1U);
    EXPECT_EQ(result.value().outputs.front().data.size_bytes(), 12U * sizeof(float));
    EXPECT_NE(result.value().outputs.front().owning_buffer, nullptr);
    const auto* actions = reinterpret_cast<const float*>(result.value().outputs.front().data.data());
    EXPECT_NEAR(actions[0], 0.2982564F, 1.0e-5F);

    remove_temperature_sensor();
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).current_state == FSMState::SHUTDOWN; }, 3s));
    EXPECT_EQ(runner.join(), Status::ThermalShutdown);
}

TEST_F(RuntimePhase3Test, OneHundredRealActivationDeactivationCyclesAreResourceStable) {
    size_t rss_after_first = 0;
    size_t fds_after_first = 0;
    size_t threads_after_first = 0;
    constexpr size_t kCycles = 100;
    for (size_t iteration = 0; iteration < kCycles; ++iteration) {
        {
            Runtime runtime(runtime_dependencies());
            ASSERT_EQ(runtime.Initialize(contract_path_.string()), Status::Ok);
            ASSERT_EQ(runtime.Recalibrate(), Status::Ok);
            std::string report;
            ASSERT_EQ(runtime.GetCalibrationReport(&report), Status::Ok);
            EXPECT_NE(report.find("\"profiles\""), std::string::npos);
            ASSERT_EQ(runtime.Stop(), Status::Ok) << "each ACTIVE cycle must explicitly release model and worker resources";
        }
        if (iteration == 0) {
            rss_after_first = process_rss_kib();
            fds_after_first = process_entry_count("/proc/self/fd");
            threads_after_first = process_entry_count("/proc/self/task");
        }
    }
    const size_t rss_after_cycles = process_rss_kib();
    const size_t fds_after_cycles = process_entry_count("/proc/self/fd");
    const size_t threads_after_cycles = process_entry_count("/proc/self/task");
    const size_t growth = rss_after_cycles > rss_after_first ? rss_after_cycles - rss_after_first : 0;
    std::cout << "100x real ONNX ACTIVE->ARMED lifecycle: RSS baseline=" << rss_after_first
              << " KiB final=" << rss_after_cycles << " KiB growth=" << growth
              << " KiB, fds baseline=" << fds_after_first << " final=" << fds_after_cycles
              << ", threads baseline=" << threads_after_first << " final=" << threads_after_cycles << '\n';
    EXPECT_LT(growth, 64U * 1024U);
    EXPECT_EQ(fds_after_cycles, fds_after_first);
    EXPECT_EQ(threads_after_cycles, threads_after_first);
}

TEST_F(RuntimePhase3Test, OrchestratesRealOnnxPatchTSTWorkloadEndToEnd) {
    const auto patchtst_model = source_path("models/timeseries/granite-patchtst-int8.onnx");
    ASSERT_TRUE(fs::is_regular_file(patchtst_model));
    const auto patchtst_contract = root_ / "patchtst_contract.yaml";
    {
        std::ofstream contract(patchtst_contract, std::ios::trunc);
        ASSERT_TRUE(contract.is_open());
        contract << "arise_contract:\n"
                 << "  mission: timeseries_forecast\n"
                 << "  version: '3.0'\n"
                 << "  workload_type: TimeSeries\n"
                 << "  constraints:\n"
                 << "    min_rate: 5.0\n"
                 << "    max_latency_p99_ms: 1000.0\n"
                 << "    min_quality_score: 0.1\n"
                 << "    max_power_w: 10.0\n"
                 << "    max_temp_c: 59.0\n"
                 << "  priority_order: [latency, quality]\n"
                 << "  model_degradation_order: [patchtst_nominal]\n"
                 << "  models:\n"
                 << "    - id: patchtst_nominal\n"
                 << "      path: " << patchtst_model.string() << "\n"
                 << "      backend: onnx@cpu\n"
                 << "      quality_score: 0.95\n"
                 << "      input_shape: [1, 512, 7]\n"
                 << "  degradation_steps:\n"
                 << "    - action: reduce_fps\n"
                 << "  thermal_thresholds:\n"
                 << "    t_safe: 35.0\n"
                 << "    t_warn: 45.0\n"
                 << "    t_action: 50.0\n"
                 << "    t_crit: 55.0\n"
                 << "    t_hard: 60.0\n"
                 << "    t_shutdown: 65.0\n"
                 << "  calibration:\n"
                 << "    n_warmup: 1\n"
                 << "    n_measure: 2\n"
                 << "    thermal_test_duration_s: 1\n"
                 << "  policy:\n"
                 << "    control_interval_ms: 25\n"
                 << "    prediction_horizon_steps: 1\n"
                 << "  safety:\n"
                 << "    hardware_trip_c: 65.0\n"
                 << "    register_kernel_trip: false\n"
                 << "  contract_infeasible_policy: warn_and_use_lightest\n";
    }

    const auto make_patchtst_input = [&]() -> Result<std::vector<backend::Tensor>> {
        std::ifstream csv(source_path("tests/fixtures/timeseries_jena_climate_512x7.csv"));
        std::string line;
        std::vector<float> values;
        values.reserve(512 * 7);
        while (std::getline(csv, line)) {
            const auto first = line.find_first_not_of(" \t\r\n");
            if (first == std::string::npos || line[first] == '#') continue;
            std::stringstream ss(line);
            std::string item;
            while (std::getline(ss, item, ',')) values.push_back(std::stof(item));
        }
        if (values.size() != 512 * 7) return Error(ErrorCode::invalid_input, "invalid 512x7 csv fixture");
        auto bytes = std::make_shared<std::vector<uint8_t>>(values.size() * sizeof(float));
        std::memcpy(bytes->data(), values.data(), bytes->size());
        backend::Tensor t;
        t.name = "past_values";
        t.shape = {1, 512, 7};
        t.data_type = backend::DataType::Float32;
        t.data = std::span<uint8_t>(bytes->data(), bytes->size());
        t.owning_buffer = std::move(bytes);
        return std::vector<backend::Tensor>{std::move(t)};
    };

    RuntimeDependencies deps;
    deps.sensor_provider = std::make_unique<LinuxSensorProvider>(root_.string());
    deps.logger = phase3_logger();
    deps.calibration_input_provider = [&](const ModelSpec&) -> Result<std::vector<backend::Tensor>> {
        return make_patchtst_input();
    };

    Runtime runtime(std::move(deps));
    ASSERT_EQ(runtime.Initialize(patchtst_contract.string()), Status::Ok);
    RuntimeThread runner(runtime);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).calibration_complete; }, 10s));

    auto inputs = make_patchtst_input();
    ASSERT_TRUE(inputs);
    auto submit_res = runtime.Submit(std::move(inputs.value()));
    ASSERT_TRUE(submit_res);
    auto wait_res = runtime.Wait(submit_res.value(), 10s);
    ASSERT_TRUE(wait_res);
    EXPECT_EQ(wait_res.value().status, backend::InferenceStatus::Completed);
    ASSERT_EQ(wait_res.value().outputs.size(), 1U);
    EXPECT_EQ(wait_res.value().outputs.front().shape, (std::vector<int64_t>{1, 96, 7}));
    EXPECT_EQ(runner.join(), Status::Ok);
}

TEST_F(RuntimePhase3Test, OrchestratesRealWhisperASRWorkloadEndToEndAndAdaptsModel) {
#ifndef HAS_WHISPER
    GTEST_SKIP() << "built with ARISE_USE_WHISPERCPP=OFF";
#endif
    const auto asr_base = source_path("models/ggml-base.bin");
    const auto asr_tiny = source_path("models/ggml-tiny.bin");
    ASSERT_TRUE(fs::is_regular_file(asr_base));
    ASSERT_TRUE(fs::is_regular_file(asr_tiny));
    const auto asr_contract = root_ / "asr_contract.yaml";
    {
        std::ofstream contract(asr_contract, std::ios::trunc);
        ASSERT_TRUE(contract.is_open());
        contract << "arise_contract:\n"
                 << "  mission: speech_recognition\n"
                 << "  version: '3.0'\n"
                 << "  workload_type: SpeechRecognition\n"
                 << "  constraints:\n"
                 << "    min_rate: 1.0\n"
                 << "    max_latency_p99_ms: 15000.0\n"
                 << "    min_quality_score: 0.1\n"
                 << "    max_power_w: 10.0\n"
                 << "    max_temp_c: 59.0\n"
                 << "  priority_order: [accuracy, latency]\n"
                 << "  model_degradation_order: [asr_base, asr_tiny]\n"
                 << "  models:\n"
                 << "    - id: asr_base\n"
                 << "      path: " << asr_base.string() << "\n"
                 << "      backend: whisper@cpu\n"
                 << "      quality_score: 0.95\n"
                 << "      input_shape: [16000]\n"
                 << "    - id: asr_tiny\n"
                 << "      path: " << asr_tiny.string() << "\n"
                 << "      backend: whisper@cpu\n"
                 << "      quality_score: 0.80\n"
                 << "      input_shape: [16000]\n"
                 << "  degradation_steps:\n"
                 << "    - action: switch_model\n"
                 << "  thermal_thresholds:\n"
                 << "    t_safe: 35.0\n"
                 << "    t_warn: 40.0\n"
                 << "    t_action: 50.0\n"
                 << "    t_crit: 55.0\n"
                 << "    t_hard: 60.0\n"
                 << "    t_shutdown: 65.0\n"
                 << "  calibration:\n"
                 << "    n_warmup: 0\n"
                 << "    n_measure: 1\n"
                 << "    thermal_test_duration_s: 1\n"
                 << "  policy:\n"
                 << "    control_interval_ms: 25\n"
                 << "    prediction_horizon_steps: 1\n"
                 << "  safety:\n"
                 << "    hardware_trip_c: 65.0\n"
                 << "    register_kernel_trip: false\n"
                 << "  contract_infeasible_policy: warn_and_use_lightest\n";
    }

    const auto wav_path = source_path("tests/fixtures/jfk.wav");
    ASSERT_TRUE(fs::is_regular_file(wav_path));

    const auto make_audio_input = [&]() -> std::vector<backend::Tensor> {
        std::ifstream file(wav_path, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        auto buf = std::make_shared<std::vector<uint8_t>>(std::move(bytes));
        backend::Tensor t;
        t.name = "audio";
        t.data_type = backend::DataType::UInt8;
        t.data = std::span<uint8_t>(buf->data(), buf->size());
        t.owning_buffer = std::move(buf);
        return {std::move(t)};
    };

    RuntimeDependencies deps;
    deps.sensor_provider = std::make_unique<LinuxSensorProvider>(root_.string());
    deps.logger = phase3_logger();
    deps.calibration_input_provider = [&](const ModelSpec&) -> Result<std::vector<backend::Tensor>> {
        return make_audio_input();
    };

    Runtime runtime(std::move(deps));
    ASSERT_EQ(runtime.Initialize(asr_contract.string()), Status::Ok);
    RuntimeThread runner(runtime);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).calibration_complete; }, 60s));

    EXPECT_EQ(status_of(runtime).active_model_id, "asr_base");

    auto req1 = runtime.Submit(make_audio_input());
    ASSERT_TRUE(req1);
    auto res1 = runtime.Wait(req1.value(), 30s);
    ASSERT_TRUE(res1);
    EXPECT_EQ(res1.value().status, backend::InferenceStatus::Completed);
    ASSERT_FALSE(res1.value().outputs.empty());
    std::string text1(reinterpret_cast<const char*>(res1.value().outputs[0].data.data()), res1.value().outputs[0].data.size_bytes());
    EXPECT_NE(text1.find("country"), std::string::npos);

    // Trigger thermal warning -> model adaptation to asr_tiny
    set_temperature(45.0);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).active_model_id == "asr_tiny"; }, 5s));
    EXPECT_EQ(status_of(runtime).current_state, FSMState::MODEL_ADAPTED);

    auto req2 = runtime.Submit(make_audio_input());
    ASSERT_TRUE(req2);
    auto res2 = runtime.Wait(req2.value(), 30s);
    ASSERT_TRUE(res2);
    EXPECT_EQ(res2.value().status, backend::InferenceStatus::Completed);
    ASSERT_FALSE(res2.value().outputs.empty());
    std::string text2(reinterpret_cast<const char*>(res2.value().outputs[0].data.data()), res2.value().outputs[0].data.size_bytes());
    EXPECT_FALSE(text2.empty());

    // Lower temperature -> recovery to asr_base after dwell
    set_temperature(30.0);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).active_model_id == "asr_base"; }, 15s));
    EXPECT_EQ(status_of(runtime).current_state, FSMState::NOMINAL);

    EXPECT_EQ(runner.join(), Status::Ok);
}

TEST_F(RuntimePhase3Test, OrchestratesRealESpeakTTSWorkloadEndToEnd) {
    const auto tts_model = source_path("models/ggml-tiny.bin");
    ASSERT_TRUE(fs::is_regular_file(tts_model));
    const auto tts_contract = root_ / "tts_contract.yaml";
    {
        std::ofstream contract(tts_contract, std::ios::trunc);
        ASSERT_TRUE(contract.is_open());
        contract << "arise_contract:\n"
                 << "  mission: text_to_speech\n"
                 << "  version: '3.0'\n"
                 << "  workload_type: SpeechSynthesis\n"
                 << "  constraints:\n"
                 << "    min_rate: 5.0\n"
                 << "    max_latency_p99_ms: 2000.0\n"
                 << "    min_quality_score: 0.1\n"
                 << "    max_power_w: 10.0\n"
                 << "    max_temp_c: 59.0\n"
                 << "  priority_order: [latency, quality]\n"
                 << "  model_degradation_order: [en-us]\n"
                 << "  models:\n"
                 << "    - id: en-us\n"
                 << "      path: " << tts_model.string() << "\n"
                 << "      backend: espeak@cpu\n"
                 << "      quality_score: 0.90\n"
                 << "      input_shape: [1]\n"
                 << "  degradation_steps:\n"
                 << "    - action: reduce_fps\n"
                 << "  thermal_thresholds:\n"
                 << "    t_safe: 35.0\n"
                 << "    t_warn: 45.0\n"
                 << "    t_action: 50.0\n"
                 << "    t_crit: 55.0\n"
                 << "    t_hard: 60.0\n"
                 << "    t_shutdown: 65.0\n"
                 << "  calibration:\n"
                 << "    n_warmup: 1\n"
                 << "    n_measure: 1\n"
                 << "    thermal_test_duration_s: 1\n"
                 << "  policy:\n"
                 << "    control_interval_ms: 25\n"
                 << "    prediction_horizon_steps: 1\n"
                 << "  safety:\n"
                 << "    hardware_trip_c: 65.0\n"
                 << "    register_kernel_trip: false\n"
                 << "  contract_infeasible_policy: warn_and_use_lightest\n";
    }

    const auto make_text_input = []() -> std::vector<backend::Tensor> {
        std::string phrase = "ARISE version two real time speech synthesis";
        auto buf = std::make_shared<std::vector<uint8_t>>(phrase.begin(), phrase.end());
        backend::Tensor t;
        t.name = "text";
        t.data_type = backend::DataType::UInt8;
        t.data = std::span<uint8_t>(buf->data(), buf->size());
        t.owning_buffer = std::move(buf);
        return {std::move(t)};
    };

    RuntimeDependencies deps;
    deps.sensor_provider = std::make_unique<LinuxSensorProvider>(root_.string());
    deps.logger = phase3_logger();
    deps.calibration_input_provider = [&](const ModelSpec&) -> Result<std::vector<backend::Tensor>> {
        return make_text_input();
    };

    Runtime runtime(std::move(deps));
    ASSERT_EQ(runtime.Initialize(tts_contract.string()), Status::Ok);
    RuntimeThread runner(runtime);
    ASSERT_TRUE(wait_until([&] { return status_of(runtime).calibration_complete; }, 10s));

    auto req = runtime.Submit(make_text_input());
    ASSERT_TRUE(req);
    auto res = runtime.Wait(req.value(), 10s);
    ASSERT_TRUE(res);
    EXPECT_EQ(res.value().status, backend::InferenceStatus::Completed);
    ASSERT_FALSE(res.value().outputs.empty());
    EXPECT_GT(res.value().outputs.front().data.size_bytes(), 0U);

    EXPECT_EQ(runner.join(), Status::Ok);
}

} // namespace
} // namespace arise
