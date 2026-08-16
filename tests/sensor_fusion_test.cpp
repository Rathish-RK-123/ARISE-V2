#include <gtest/gtest.h>

#include "arise/wal/plugin_abi.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

constexpr std::array<int64_t, 2> kVectorShape{1, 3};
constexpr std::array<int64_t, 2> kScalarShape{1, 1};
using Stream = std::array<float, 3>;

struct StreamRow {
    Stream imu;
    Stream wheel_odometry;
    Stream gps;
};

struct FusionResult {
    Stream state{};
    Stream weights{};
    float innovation_rms{};
};

std::filesystem::path locate_file(const std::filesystem::path& relative_path) {
    for (const auto& candidate : {relative_path, std::filesystem::path("..") / relative_path,
                                  std::filesystem::path("../..") / relative_path}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::filesystem::path config_path() { return locate_file("models/sensor_fusion/weighted_fusion_v1.json"); }
std::filesystem::path fixture_path() { return locate_file("tests/fixtures/sensor_fusion_streams.csv"); }

std::filesystem::path plugin_library_path() {
#ifdef ARISE_SENSOR_FUSION_PLUGIN_PATH
    const std::filesystem::path configured_plugin(ARISE_SENSOR_FUSION_PLUGIN_PATH);
    if (std::filesystem::is_regular_file(configured_plugin)) return configured_plugin;
#endif
    return {};
}

std::vector<StreamRow> read_stream_rows() {
    std::ifstream stream(fixture_path());
    std::vector<StreamRow> rows;
    std::string line;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream columns(line);
        std::string item;
        std::vector<std::string> values;
        while (std::getline(columns, item, ',')) values.push_back(item);
        if (values.size() != 10) return {};
        StreamRow row{};
        try {
            for (size_t axis = 0; axis < 3; ++axis) row.imu[axis] = std::stof(values[axis + 1]);
            for (size_t axis = 0; axis < 3; ++axis) row.wheel_odometry[axis] = std::stof(values[axis + 4]);
            for (size_t axis = 0; axis < 3; ++axis) row.gps[axis] = std::stof(values[axis + 7]);
        } catch (const std::exception&) {
            return {};
        }
        rows.push_back(row);
    }
    return rows;
}

CTensor stream_tensor(const char* name, Stream& values) {
    CTensor tensor{};
    tensor.name = name;
    tensor.shape = kVectorShape.data();
    tensor.num_dims = kVectorShape.size();
    tensor.data_type = 0;
    tensor.data = values.data();
    tensor.data_size = values.size() * sizeof(float);
    return tensor;
}

std::array<CTensor, 3> all_streams(StreamRow& row) {
    return {stream_tensor("imu", row.imu), stream_tensor("wheel_odometry", row.wheel_odometry), stream_tensor("gps", row.gps)};
}

int invoke_fusion(decltype(&arise_plugin_backend_infer) infer, decltype(&arise_plugin_free_output) free_output,
                  ARISEBackendHandle* backend, ARISEModelHandle* model, CTensor* inputs, size_t input_count,
                  FusionResult* result = nullptr) {
    std::array<CTensor, 3> outputs{};
    const int status = infer(backend, model, inputs, input_count, outputs.data(), outputs.size());
    if (status == 0 && result != nullptr) {
        if (outputs[0].data == nullptr || outputs[1].data == nullptr || outputs[2].data == nullptr ||
            outputs[0].name == nullptr || outputs[1].name == nullptr || outputs[2].name == nullptr ||
            std::strcmp(outputs[0].name, "fused_state") != 0 || std::strcmp(outputs[1].name, "sensor_weights") != 0 ||
            std::strcmp(outputs[2].name, "innovation_rms") != 0 || outputs[0].shape == nullptr || outputs[1].shape == nullptr ||
            outputs[2].shape == nullptr || !std::equal(kVectorShape.begin(), kVectorShape.end(), outputs[0].shape) ||
            !std::equal(kVectorShape.begin(), kVectorShape.end(), outputs[1].shape) ||
            !std::equal(kScalarShape.begin(), kScalarShape.end(), outputs[2].shape) ||
            outputs[0].data_size != sizeof(result->state) || outputs[1].data_size != sizeof(result->weights) ||
            outputs[2].data_size != sizeof(result->innovation_rms)) {
            for (const auto& output : outputs) free_output(output.data);
            return -1;
        }
        std::memcpy(result->state.data(), outputs[0].data, sizeof(result->state));
        std::memcpy(result->weights.data(), outputs[1].data, sizeof(result->weights));
        std::memcpy(&result->innovation_rms, outputs[2].data, sizeof(result->innovation_rms));
    }
    for (const auto& output : outputs) free_output(output.data);
    return status;
}

int invoke_fusion(decltype(&arise_plugin_backend_infer) infer, decltype(&arise_plugin_free_output) free_output,
                  ARISEBackendHandle* backend, ARISEModelHandle* model, StreamRow& row, FusionResult* result = nullptr) {
    auto inputs = all_streams(row);
    return invoke_fusion(infer, free_output, backend, model, inputs.data(), inputs.size(), result);
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored >> resident_pages)) return 0;
    return resident_pages * static_cast<size_t>(sysconf(_SC_PAGESIZE) / 1024);
}

} // namespace

TEST(SensorFusionTest, ExecutesRealWeightedFusionFromResolvedConfiguration) {
    const auto model_config = config_path();
    auto rows = read_stream_rows();
    ASSERT_FALSE(model_config.empty());
    ASSERT_EQ(rows.size(), 2U);
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "WeightedFusionCPU");
    ASSERT_NE(backend, nullptr);
    // Supplied paths pass through the common canonical regular-file resolver.
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "weighted_fusion_v1.json", model_config.c_str());
    ASSERT_NE(model, nullptr);
    FusionResult nominal{};
    ASSERT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[0], &nominal), 0);
    EXPECT_NEAR(nominal.state[0], 1.3F, 1.0e-6F);
    EXPECT_NEAR(nominal.state[1], 2.6F, 1.0e-6F);
    EXPECT_NEAR(nominal.state[2], 5.86F, 1.0e-6F);
    EXPECT_NEAR(nominal.weights[0], 0.2F, 1.0e-6F);
    EXPECT_NEAR(nominal.weights[1], 0.3F, 1.0e-6F);
    EXPECT_NEAR(nominal.weights[2], 0.5F, 1.0e-6F);
    EXPECT_TRUE(std::isfinite(nominal.innovation_rms));
    EXPECT_GT(nominal.innovation_rms, 0.0F);
    FusionResult repeated{};
    ASSERT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[0], &repeated), 0);
    EXPECT_EQ(repeated.state, nominal.state);
    EXPECT_EQ(repeated.weights, nominal.weights);
    EXPECT_EQ(repeated.innovation_rms, nominal.innovation_rms);
    FusionResult noisy{};
    ASSERT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[1], &noisy), 0);
    EXPECT_GT(noisy.innovation_rms, nominal.innovation_rms);
    EXPECT_GT(noisy.state[0], nominal.state[0] + 5.0F);
    std::cout << std::fixed << std::setprecision(6) << "Weighted fusion nominal state=[" << nominal.state[0] << ','
              << nominal.state[1] << ',' << nominal.state[2] << "], innovation_rms=" << nominal.innovation_rms
              << "; noisy GPS innovation_rms=" << noisy.innovation_rms << '\n';
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(SensorFusionTest, DegradedMissingSensorRenormalizesWeightsAndInvalidInputsFail) {
    const auto model_config = config_path();
    auto rows = read_stream_rows();
    ASSERT_FALSE(model_config.empty()); ASSERT_EQ(rows.size(), 2U);
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "weighted_fusion"); ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "weighted_fusion_v1.json", model_config.c_str()); ASSERT_NE(model, nullptr);
    auto inputs = all_streams(rows[0]);
    FusionResult degraded{};
    ASSERT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, inputs.data(), 2, &degraded), 0);
    EXPECT_NEAR(degraded.weights[0], 0.4F, 1.0e-6F);
    EXPECT_NEAR(degraded.weights[1], 0.6F, 1.0e-6F);
    EXPECT_EQ(degraded.weights[2], 0.0F);
    EXPECT_NEAR(degraded.state[0], 0.6F, 1.0e-6F);
    EXPECT_NEAR(degraded.state[1], 1.2F, 1.0e-6F);
    EXPECT_NEAR(degraded.state[2], 5.72F, 1.0e-6F);
    Stream invalid_imu = rows[0].imu;
    invalid_imu[1] = std::numeric_limits<float>::quiet_NaN();
    auto invalid = all_streams(rows[0]); invalid[0] = stream_tensor("imu", invalid_imu);
    EXPECT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, invalid.data(), invalid.size()), -1);
    EXPECT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, inputs.data(), 1), -1);
    arise_plugin_backend_unload_model(backend, model); arise_plugin_destroy_backend(backend); arise_plugin_destroy(plugin);
}

TEST(SensorFusionTest, RealFusionCanRunOffControlLoopAndRepeatedOutputsAreRssStable) {
    const auto model_config = config_path();
    auto rows = read_stream_rows();
    ASSERT_FALSE(model_config.empty()); ASSERT_EQ(rows.size(), 2U);
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "WeightedFusionCPU"); ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "weighted_fusion_v1.json", model_config.c_str()); ASSERT_NE(model, nullptr);
    ASSERT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[0]), 0);
    const size_t rss_after_warmup = process_rss_kib();
    std::atomic<size_t> completed_fusions{0};
    std::thread fusion_worker([&] {
        for (size_t index = 0; index < 20000; ++index) {
            if (invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[index % rows.size()]) == 0) {
                completed_fusions.fetch_add(1, std::memory_order_relaxed);
            }
        }
    });
    double maximum_control_tick_ms = 0.0;
    for (size_t iteration = 0; iteration < 4000; ++iteration) {
        const auto tick_started = std::chrono::steady_clock::now();
        CQoSHint* hints = nullptr;
        const size_t hint_count = arise_plugin_get_default_qos_hints(plugin, &hints);
        ASSERT_EQ(hint_count, 3U); ASSERT_NE(hints, nullptr);
        EXPECT_STREQ(hints[0].value, "weighted_scalar_fusion");
        arise_plugin_free_qos_hints(hints);
        maximum_control_tick_ms = std::max(maximum_control_tick_ms,
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_started).count());
    }
    fusion_worker.join();
    const size_t rss_after_repeated = process_rss_kib();
    const size_t growth = rss_after_repeated > rss_after_warmup ? rss_after_repeated - rss_after_warmup : 0;
    std::cout << "Weighted fusion async/RSS: real fusions=" << completed_fusions.load() << ", warm=" << rss_after_warmup
              << " KiB, after 20000=" << rss_after_repeated << " KiB, growth=" << growth
              << " KiB, max control tick=" << maximum_control_tick_ms << " ms\n";
    EXPECT_EQ(completed_fusions.load(), 20000U);
    EXPECT_LT(maximum_control_tick_ms, 200.0);
    EXPECT_LT(growth, 4096U);
    arise_plugin_backend_unload_model(backend, model); arise_plugin_destroy_backend(backend); arise_plugin_destroy(plugin);
}

TEST(SensorFusionTest, DynamicCAbiRoutesConfigHandlesAndTransfersOwnedOutputs) {
    const auto model_config = config_path();
    const auto plugin_path = plugin_library_path();
    auto rows = read_stream_rows();
    ASSERT_FALSE(model_config.empty()); ASSERT_FALSE(plugin_path.empty()); ASSERT_EQ(rows.size(), 2U);
    void* library = dlopen(plugin_path.c_str(), RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(library, nullptr) << dlerror();
    const auto create = reinterpret_cast<decltype(&arise_plugin_create)>(dlsym(library, "arise_plugin_create"));
    const auto destroy = reinterpret_cast<decltype(&arise_plugin_destroy)>(dlsym(library, "arise_plugin_destroy"));
    const auto create_backend = reinterpret_cast<decltype(&arise_plugin_create_backend)>(dlsym(library, "arise_plugin_create_backend"));
    const auto destroy_backend = reinterpret_cast<decltype(&arise_plugin_destroy_backend)>(dlsym(library, "arise_plugin_destroy_backend"));
    const auto load_model = reinterpret_cast<decltype(&arise_plugin_backend_load_model)>(dlsym(library, "arise_plugin_backend_load_model"));
    const auto unload_model = reinterpret_cast<decltype(&arise_plugin_backend_unload_model)>(dlsym(library, "arise_plugin_backend_unload_model"));
    const auto infer = reinterpret_cast<decltype(&arise_plugin_backend_infer)>(dlsym(library, "arise_plugin_backend_infer"));
    const auto free_output = reinterpret_cast<decltype(&arise_plugin_free_output)>(dlsym(library, "arise_plugin_free_output"));
    ASSERT_NE(create, nullptr); ASSERT_NE(destroy, nullptr); ASSERT_NE(create_backend, nullptr); ASSERT_NE(destroy_backend, nullptr);
    ASSERT_NE(load_model, nullptr); ASSERT_NE(unload_model, nullptr); ASSERT_NE(infer, nullptr); ASSERT_NE(free_output, nullptr);
    ARISEPluginHandle* plugin = create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = create_backend(plugin, "WeightedFusionCPU"); ASSERT_NE(backend, nullptr);
    EXPECT_EQ(load_model(backend, "../weighted_fusion_v1.json", model_config.c_str()), nullptr);
    ARISEModelHandle* first = load_model(backend, "weighted_fusion_v1.json", model_config.c_str());
    ARISEModelHandle* second = load_model(backend, "weighted_fusion_v1.json", model_config.c_str());
    ASSERT_NE(first, nullptr); ASSERT_NE(second, nullptr);
    FusionResult primary{}; FusionResult secondary{};
    ASSERT_EQ(invoke_fusion(infer, free_output, backend, first, rows[0], &primary), 0);
    ASSERT_EQ(invoke_fusion(infer, free_output, backend, second, rows[0], &secondary), 0);
    EXPECT_EQ(primary.state, secondary.state); EXPECT_EQ(primary.weights, secondary.weights);
    EXPECT_NEAR(primary.state[2], 5.86F, 1.0e-6F);
    unload_model(backend, second); unload_model(backend, first); destroy_backend(backend); destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(SensorFusionTest, FrequencyDegradationReducesRealFusionAdmissionAndRecoveryRestoresIt) {
    const auto model_config = config_path();
    auto rows = read_stream_rows();
    ASSERT_FALSE(model_config.empty()); ASSERT_EQ(rows.size(), 2U);
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "WeightedFusionCPU"); ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "weighted_fusion_v1.json", model_config.c_str()); ASSERT_NE(model, nullptr);
    const auto count_executed = [&] {
        size_t executed = 0;
        for (size_t request = 0; request < 6; ++request) {
            const int status = invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[0]);
            if (status == 0) ++executed; else EXPECT_EQ(status, -2);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return executed;
    };
    const size_t nominal = count_executed(); EXPECT_EQ(nominal, 6U);
    CActionPayload action{}; action.type = ARISE_ACTION_RATE_CHANGE; action.data.rate_change.target_rate = 2.0F;
    arise_plugin_execute_action(plugin, "REDUCE_FUSION_FREQUENCY", &action);
    const size_t degraded = count_executed(); EXPECT_EQ(degraded, 1U);
    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    EXPECT_EQ(invoke_fusion(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, rows[0]), 0);
    std::cout << "Weighted fusion degradation cost: nominal=" << nominal << " real fusions/6; 2 Hz degraded="
              << degraded << "/6; recovery admitted immediate fusion\n";
    arise_plugin_backend_unload_model(backend, model); arise_plugin_destroy_backend(backend); arise_plugin_destroy(plugin);
}

TEST(SensorFusionTest, GenericResolverMetricsAndRecoveryGraphAreAccurate) {
    const auto model_config = config_path();
    ASSERT_FALSE(model_config.empty());
    ARISEPluginHandle* plugin = arise_plugin_create(); ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "WeightedFusionCPU"); ASSERT_NE(backend, nullptr);
    const char* previous_directory = std::getenv("ARISE_MODEL_DIR");
    const std::string previous = previous_directory == nullptr ? "" : previous_directory;
    ASSERT_EQ(setenv("ARISE_MODEL_DIR", model_config.parent_path().c_str(), 1), 0);
    ARISEModelHandle* resolved_from_environment = arise_plugin_backend_load_model(backend, "weighted_fusion_v1.json", "");
    if (previous_directory == nullptr) unsetenv("ARISE_MODEL_DIR"); else setenv("ARISE_MODEL_DIR", previous.c_str(), 1);
    ASSERT_NE(resolved_from_environment, nullptr);
    CMetricDef* metrics = nullptr;
    ASSERT_EQ(arise_plugin_get_metrics(plugin, &metrics), 5U); ASSERT_NE(metrics, nullptr);
    EXPECT_STREQ(metrics[0].name, "sensor_fusion_latency_ms"); EXPECT_STREQ(metrics[3].name, "sensor_fusion_innovation_rms");
    arise_plugin_free_metrics(metrics);
    CStateGraph* graph = arise_plugin_get_graph(plugin); ASSERT_NE(graph, nullptr); ASSERT_EQ(graph->num_nodes, 4U);
    EXPECT_STREQ(graph->nodes[1].name, "REDUCE_FUSION_FREQUENCY");
    CTelemetryMetric hot{"temp_cpu", 74.0}; CTelemetryMetric cool{"temp_cpu", 67.0};
    EXPECT_TRUE(arise_plugin_eval_escalation(plugin, "NOMINAL", "REDUCE_FUSION_FREQUENCY", &hot, 1));
    EXPECT_TRUE(arise_plugin_eval_recovery(plugin, "REDUCE_FUSION_FREQUENCY", "NOMINAL", &cool, 1));
    arise_plugin_free_graph(graph);
    arise_plugin_backend_unload_model(backend, resolved_from_environment); arise_plugin_destroy_backend(backend); arise_plugin_destroy(plugin);
}
