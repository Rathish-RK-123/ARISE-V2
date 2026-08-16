#include <gtest/gtest.h>

#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_abi.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace arise::backend;

namespace {

constexpr std::array<int64_t, 2> kInputShape{1, 7};
constexpr std::array<int64_t, 2> kOutputShape{1, 1};
using FeatureVector = std::array<float, 7>;

struct AnomalyResult {
    int64_t label{};
    float margin{};
    float score_sample{};
};

std::filesystem::path locate_file(const std::filesystem::path& relative_path) {
    for (const auto& candidate : {relative_path, std::filesystem::path("..") / relative_path,
                                  std::filesystem::path("../..") / relative_path}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::filesystem::path anomaly_model_path() {
    return locate_file("models/anomaly/jena-isolation-forest.onnx");
}

std::filesystem::path anomaly_fixture_path() {
    return locate_file("tests/fixtures/anomaly_jena_climate_vectors.csv");
}

std::filesystem::path plugin_library_path() {
#ifdef ARISE_ANOMALY_PLUGIN_PATH
    const std::filesystem::path configured_plugin(ARISE_ANOMALY_PLUGIN_PATH);
    if (std::filesystem::is_regular_file(configured_plugin)) return configured_plugin;
#endif
    return {};
}

std::vector<FeatureVector> read_observed_vectors() {
    std::ifstream stream(anomaly_fixture_path());
    std::vector<FeatureVector> vectors;
    std::string line;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream row(line);
        std::string item;
        FeatureVector values{};
        size_t column = 0;
        while (std::getline(row, item, ',')) {
            if (column == values.size()) return {};
            values[column++] = std::stof(item);
        }
        if (column != values.size()) return {};
        vectors.push_back(values);
    }
    return vectors;
}

Tensor as_model_input(FeatureVector& values) {
    Tensor tensor;
    tensor.name = "X";
    tensor.shape.assign(kInputShape.begin(), kInputShape.end());
    tensor.data_type = DataType::Float32;
    tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(values.data()), values.size() * sizeof(float));
    return tensor;
}

InferenceResult submit_and_wait(ONNXEngine& engine, IModelHandle* handle, FeatureVector& values) {
    InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {as_model_input(values)};
    const auto submitted = engine.submit(std::move(request));
    EXPECT_TRUE(submitted);
    if (!submitted) return {};
    const auto completed = engine.wait(submitted.value(), std::chrono::seconds(15));
    EXPECT_TRUE(completed);
    return completed ? completed.value() : InferenceResult{};
}

bool tensor_is(const Tensor& tensor, const char* name, DataType type, size_t bytes) {
    return tensor.name == name && tensor.data_type == type &&
           tensor.shape == std::vector<int64_t>(kOutputShape.begin(), kOutputShape.end()) && tensor.data.size_bytes() == bytes;
}

AnomalyResult parse_result(const InferenceResult& result) {
    if (result.status != InferenceStatus::Completed || result.outputs.size() != 3 ||
        !tensor_is(result.outputs[0], "label", DataType::Int64, sizeof(int64_t)) ||
        !tensor_is(result.outputs[1], "scores", DataType::Float32, sizeof(float)) ||
        !tensor_is(result.outputs[2], "score_samples", DataType::Float32, sizeof(float))) {
        return {};
    }
    AnomalyResult parsed;
    std::memcpy(&parsed.label, result.outputs[0].data.data(), sizeof(parsed.label));
    std::memcpy(&parsed.margin, result.outputs[1].data.data(), sizeof(parsed.margin));
    std::memcpy(&parsed.score_sample, result.outputs[2].data.data(), sizeof(parsed.score_sample));
    return parsed;
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored >> resident_pages)) return 0;
    return resident_pages * 4U;
}

CTensor c_abi_input(FeatureVector& values) {
    CTensor input{};
    input.name = "X";
    input.shape = kInputShape.data();
    input.num_dims = kInputShape.size();
    input.data_type = 0;
    input.data = values.data();
    input.data_size = values.size() * sizeof(float);
    return input;
}

int invoke_c_abi(decltype(&arise_plugin_backend_infer) infer, decltype(&arise_plugin_free_output) free_output,
                 ARISEBackendHandle* backend, ARISEModelHandle* model, FeatureVector& values, AnomalyResult* parsed = nullptr) {
    auto input = c_abi_input(values);
    std::array<CTensor, 3> outputs{};
    const int result = infer(backend, model, &input, 1, outputs.data(), outputs.size());
    if (result == 0 && parsed != nullptr) {
        if (outputs[0].data == nullptr || outputs[1].data == nullptr || outputs[2].data == nullptr) return -1;
        std::memcpy(&parsed->label, outputs[0].data, sizeof(parsed->label));
        std::memcpy(&parsed->margin, outputs[1].data, sizeof(parsed->margin));
        std::memcpy(&parsed->score_sample, outputs[2].data, sizeof(parsed->score_sample));
    }
    for (const auto& output : outputs) free_output(output.data);
    return result;
}

} // namespace

TEST(AnomalyEngineTest, ScoresHeldOutObservedClimateVectorsWithRealIsolationForest) {
    const auto model_path = anomaly_model_path();
    auto observed = read_observed_vectors();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed.size(), 3U);

    ONNXEngine engine;
    const auto capabilities = engine.get_capabilities();
    EXPECT_TRUE(capabilities.supports_async);
    EXPECT_TRUE(capabilities.supports_batching);
    EXPECT_NE(std::find(capabilities.supported_precisions.begin(), capabilities.supported_precisions.end(), DataType::Float32),
              capabilities.supported_precisions.end());
    auto loaded = engine.load_model("jena-isolation-forest", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded.value());

    const auto anomalous = parse_result(submit_and_wait(engine, handle.get(), observed[0]));
    const auto normal = parse_result(submit_and_wait(engine, handle.get(), observed[1]));
    const auto very_normal = parse_result(submit_and_wait(engine, handle.get(), observed[2]));
    EXPECT_EQ(anomalous.label, -1) << "The held-out cold observation is model-classified as anomalous";
    EXPECT_EQ(normal.label, 1);
    EXPECT_EQ(very_normal.label, 1);
    EXPECT_LT(anomalous.margin, 0.0F) << "IsolationForest's decision threshold is zero";
    EXPECT_GT(normal.margin, 0.0F);
    EXPECT_GT(very_normal.margin, normal.margin);
    EXPECT_TRUE(std::isfinite(anomalous.score_sample));
    EXPECT_NEAR(anomalous.margin, -0.0495325F, 1.0e-4F);
    EXPECT_NEAR(normal.margin, 0.1911380F, 1.0e-4F);
    std::cout << std::fixed << std::setprecision(6)
              << "IsolationForest held-out climate scores: anomalous label=" << anomalous.label
              << ", margin=" << anomalous.margin << ", score_sample=" << anomalous.score_sample
              << "; normal label=" << normal.label << ", margin=" << normal.margin << '\n';

    const auto repeated = parse_result(submit_and_wait(engine, handle.get(), observed[0]));
    EXPECT_EQ(repeated.label, anomalous.label);
    EXPECT_NEAR(repeated.margin, anomalous.margin, 1.0e-7F);
    EXPECT_NEAR(repeated.score_sample, anomalous.score_sample, 1.0e-7F);
}

TEST(AnomalyEngineTest, AsyncControlTicksRemainBelow200msAndRepeatedScoringIsRssStable) {
    const auto model_path = anomaly_model_path();
    auto observed = read_observed_vectors();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed.size(), 3U);
    const size_t rss_before = process_rss_kib();
    ONNXEngine engine;
    auto loaded = engine.load_model("jena-isolation-forest", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded.value());

    InferenceRequest request;
    request.model_handle = handle.get();
    request.model_id = handle->get_id();
    request.inputs = {as_model_input(observed[0])};
    const auto submitted = engine.submit(std::move(request));
    ASSERT_TRUE(submitted);
    double maximum_tick_ms = 0.0;
    InferenceStatus status = InferenceStatus::Pending;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto tick_start = std::chrono::steady_clock::now();
        const auto polled = engine.poll(submitted.value());
        ASSERT_TRUE(polled);
        maximum_tick_ms = std::max(maximum_tick_ms,
                                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start).count());
        status = polled.value();
        if (status == InferenceStatus::Completed || status == InferenceStatus::Failed || status == InferenceStatus::Cancelled) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(status, InferenceStatus::Completed);
    const auto warm_result = engine.wait(submitted.value(), std::chrono::seconds(1));
    ASSERT_TRUE(warm_result);
    ASSERT_EQ(parse_result(warm_result.value()).label, -1);
    const size_t rss_after_warmup = process_rss_kib();
    for (size_t iteration = 0; iteration < 30; ++iteration) {
        const auto result = parse_result(submit_and_wait(engine, handle.get(), observed[iteration % observed.size()]));
        EXPECT_TRUE(std::isfinite(result.margin));
        EXPECT_TRUE(std::isfinite(result.score_sample));
    }
    const size_t rss_after_repeated = process_rss_kib();
    const size_t repeated_growth = rss_after_repeated > rss_after_warmup ? rss_after_repeated - rss_after_warmup : 0;
    std::cout << "IsolationForest async/RSS: before=" << rss_before << " KiB, warm=" << rss_after_warmup
              << " KiB, after 30 real scores=" << rss_after_repeated << " KiB, repeated growth=" << repeated_growth
              << " KiB, max control tick=" << maximum_tick_ms << " ms\n";
    EXPECT_LT(maximum_tick_ms, 200.0);
    EXPECT_LT(repeated_growth, 4096U);
}

TEST(AnomalyEngineTest, CancelsQueuedRealScoreBeforeExecution) {
    const auto model_path = anomaly_model_path();
    auto observed = read_observed_vectors();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed.size(), 3U);
    ONNXEngine engine;
    auto loaded = engine.load_model("jena-isolation-forest", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded.value());
    const auto make_request = [&] {
        InferenceRequest request;
        request.model_handle = handle.get();
        request.model_id = handle->get_id();
        request.inputs = {as_model_input(observed[0])};
        return request;
    };
    const auto first = engine.submit(make_request());
    const auto second = engine.submit(make_request());
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    ASSERT_TRUE(engine.cancel(second.value()));
    const auto cancelled = engine.wait(second.value(), std::chrono::seconds(1));
    ASSERT_TRUE(cancelled);
    ASSERT_EQ(cancelled.value().status, InferenceStatus::Cancelled);
    const auto completed = engine.wait(first.value(), std::chrono::seconds(15));
    ASSERT_TRUE(completed);
    ASSERT_EQ(completed.value().status, InferenceStatus::Completed);
}

TEST(AnomalyPluginTest, DynamicCAbiRoutesModelsAndReturnsOwnedRealScores) {
    const auto model_path = anomaly_model_path();
    const auto plugin_path = plugin_library_path();
    auto observed = read_observed_vectors();
    ASSERT_FALSE(model_path.empty());
    ASSERT_FALSE(plugin_path.empty());
    ASSERT_EQ(observed.size(), 3U);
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

    ARISEPluginHandle* plugin = create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(load_model(backend, "../invalid", model_path.c_str()), nullptr);
    ARISEModelHandle* primary = load_model(backend, "jena-isolation-forest-primary", model_path.c_str());
    ARISEModelHandle* secondary = load_model(backend, "jena-isolation-forest-secondary", model_path.c_str());
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);

    auto input = c_abi_input(observed[0]);
    std::array<CTensor, 3> outputs{};
    ASSERT_EQ(infer(backend, primary, &input, 1, outputs.data(), outputs.size()), 0);
    ASSERT_NE(outputs[0].data, nullptr); ASSERT_NE(outputs[1].data, nullptr); ASSERT_NE(outputs[2].data, nullptr);
    EXPECT_STREQ(outputs[0].name, "label"); EXPECT_STREQ(outputs[1].name, "scores"); EXPECT_STREQ(outputs[2].name, "score_samples");
    for (const auto& output : outputs) {
        ASSERT_NE(output.shape, nullptr);
        EXPECT_EQ(output.num_dims, kOutputShape.size());
        EXPECT_TRUE(std::equal(kOutputShape.begin(), kOutputShape.end(), output.shape));
    }
    EXPECT_EQ(outputs[0].data_type, 4); EXPECT_EQ(outputs[1].data_type, 0); EXPECT_EQ(outputs[2].data_type, 0);
    EXPECT_EQ(outputs[0].data_size, sizeof(int64_t)); EXPECT_EQ(outputs[1].data_size, sizeof(float)); EXPECT_EQ(outputs[2].data_size, sizeof(float));
    AnomalyResult primary_result{};
    std::memcpy(&primary_result.label, outputs[0].data, sizeof(primary_result.label));
    std::memcpy(&primary_result.margin, outputs[1].data, sizeof(primary_result.margin));
    std::memcpy(&primary_result.score_sample, outputs[2].data, sizeof(primary_result.score_sample));
    EXPECT_EQ(primary_result.label, -1); EXPECT_LT(primary_result.margin, 0.0F);
    for (const auto& output : outputs) free_output(output.data);

    AnomalyResult secondary_result{};
    ASSERT_EQ(invoke_c_abi(infer, free_output, backend, secondary, observed[0], &secondary_result), 0);
    EXPECT_EQ(secondary_result.label, primary_result.label);
    EXPECT_NEAR(secondary_result.margin, primary_result.margin, 1.0e-7F);
    auto malformed = input;
    const std::array<int64_t, 2> malformed_shape{1, 6};
    malformed.shape = malformed_shape.data();
    std::array<CTensor, 3> malformed_outputs{};
    EXPECT_EQ(infer(backend, primary, &malformed, 1, malformed_outputs.data(), malformed_outputs.size()), -1);
    unload_model(backend, secondary);
    unload_model(backend, primary);
    destroy_backend(backend);
    destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(AnomalyPluginTest, FrequencyDegradationReducesRealScoringAndRecoveryRestoresAdmission) {
    const auto model_path = anomaly_model_path();
    auto observed = read_observed_vectors();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed.size(), 3U);
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "jena-isolation-forest", model_path.c_str());
    ASSERT_NE(model, nullptr);
    const auto count_executed = [&] {
        size_t executed = 0;
        for (size_t request = 0; request < 6; ++request) {
            const int result = invoke_c_abi(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, observed[0]);
            if (result == 0) ++executed;
            else EXPECT_EQ(result, -2);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return executed;
    };
    const size_t nominal_executed = count_executed();
    EXPECT_EQ(nominal_executed, 6U);
    CActionPayload rate_action{};
    rate_action.type = ARISE_ACTION_RATE_CHANGE;
    rate_action.data.rate_change.target_rate = 2.0F;
    arise_plugin_execute_action(plugin, "REDUCE_INFERENCE_FREQUENCY", &rate_action);
    const size_t degraded_executed = count_executed();
    EXPECT_EQ(degraded_executed, 1U);
    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    EXPECT_EQ(invoke_c_abi(arise_plugin_backend_infer, arise_plugin_free_output, backend, model, observed[0]), 0);
    std::cout << "IsolationForest degradation cost: nominal=" << nominal_executed
              << " real scores/6 requests; 2 Hz degraded=" << degraded_executed << "/6; recovery admitted immediate next request\n";
    CStateGraph* graph = arise_plugin_get_graph(plugin);
    ASSERT_NE(graph, nullptr);
    ASSERT_EQ(graph->num_nodes, 4U);
    EXPECT_STREQ(graph->nodes[1].name, "REDUCE_INFERENCE_FREQUENCY");
    arise_plugin_free_graph(graph);
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(AnomalyPluginTest, MetricsDescribeActualIsolationForestOperations) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    CMetricDef* metrics = nullptr;
    ASSERT_EQ(arise_plugin_get_metrics(plugin, &metrics), 5U);
    ASSERT_NE(metrics, nullptr);
    EXPECT_STREQ(metrics[0].name, "anomaly_inference_latency_ms");
    EXPECT_STREQ(metrics[1].name, "anomaly_inferences_per_sec");
    EXPECT_STREQ(metrics[2].name, "anomaly_decision_margin");
    EXPECT_STREQ(metrics[3].name, "anomaly_threshold");
    EXPECT_STREQ(metrics[4].name, "anomaly_feature_count");
    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(plugin);
}
