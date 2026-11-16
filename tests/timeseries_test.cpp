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
#include <numeric>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace arise::backend;

namespace {

constexpr std::array<int64_t, 3> kInputShape{1, 512, 7};
constexpr std::array<int64_t, 3> kOutputShape{1, 96, 7};
constexpr size_t kInputElements = 512U * 7U;
constexpr size_t kOutputElements = 96U * 7U;

std::filesystem::path locate_file(const std::filesystem::path& relative_path) {
    for (const auto& candidate : {relative_path, std::filesystem::path("..") / relative_path,
                                  std::filesystem::path("../..") / relative_path}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::filesystem::path patchtst_model_path() {
    return locate_file("models/timeseries/granite-patchtst-int8.onnx");
}

std::filesystem::path jena_fixture_path() {
    return locate_file("tests/fixtures/timeseries_jena_climate_512x7.csv");
}

std::filesystem::path plugin_library_path() {
#ifdef ARISE_TIMESERIES_PLUGIN_PATH
    const std::filesystem::path configured_plugin(ARISE_TIMESERIES_PLUGIN_PATH);
    if (std::filesystem::is_regular_file(configured_plugin)) return configured_plugin;
#endif
    for (const auto& candidate : {std::filesystem::path("arise_plugin_timeseries.so"),
                                  std::filesystem::path("../arise_plugin_timeseries.so"),
                                  std::filesystem::path("build/arise_plugin_timeseries.so"),
                                  std::filesystem::path("../build/arise_plugin_timeseries.so"),
                                  std::filesystem::path("build-ort129/arise_plugin_timeseries.so"),
                                  std::filesystem::path("../build-ort129/arise_plugin_timeseries.so")}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::vector<float> read_jena_climate_fixture() {
    const auto fixture = jena_fixture_path();
    if (fixture.empty()) return {};
    std::ifstream stream(fixture);
    std::vector<float> values;
    std::string line;
    while (std::getline(stream, line)) {
        const auto first = line.find_first_not_of(" \t\r\n");
        if (first == std::string::npos || line[first] == '#') continue;
        std::stringstream row(line);
        std::string item;
        size_t columns = 0;
        while (std::getline(row, item, ',')) {
            values.push_back(std::stof(item));
            ++columns;
        }
        if (columns != static_cast<size_t>(kInputShape[2])) return {};
    }
    return values.size() == kInputElements ? values : std::vector<float>{};
}

Tensor as_patchtst_input(std::vector<float>& values) {
    Tensor tensor;
    tensor.name = "past_values";
    tensor.shape.assign(kInputShape.begin(), kInputShape.end());
    tensor.data_type = DataType::Float32;
    tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(values.data()), values.size() * sizeof(float));
    return tensor;
}

InferenceResult submit_and_wait(ONNXEngine& engine, IModelHandle* handle, std::vector<float>& values) {
    InferenceRequest request;
    request.model_handle = handle;
    request.model_id = handle->get_id();
    request.inputs = {as_patchtst_input(values)};
    const auto submitted = engine.submit(std::move(request));
    EXPECT_TRUE(submitted);
    if (!submitted) return {};
    const auto completed = engine.wait(submitted.value(), std::chrono::seconds(15));
    EXPECT_TRUE(completed);
    return completed ? completed.value() : InferenceResult{};
}

std::vector<float> copy_forecast(const InferenceResult& result) {
    if (result.outputs.size() != 1) return {};
    const auto& output = result.outputs.front();
    if (output.data_type != DataType::Float32 || output.data.size_bytes() != kOutputElements * sizeof(float)) return {};
    const auto* begin = reinterpret_cast<const float*>(output.data.data());
    return {begin, begin + kOutputElements};
}

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored >> resident_pages)) return 0;
    return resident_pages * 4U;
}

double population_variance(const std::vector<float>& values) {
    if (values.empty()) return 0.0;
    const double mean = std::accumulate(values.begin(), values.end(), 0.0) / static_cast<double>(values.size());
    double sum = 0.0;
    for (const float value : values) {
        const double delta = static_cast<double>(value) - mean;
        sum += delta * delta;
    }
    return sum / static_cast<double>(values.size());
}

double l2_difference(const std::vector<float>& first, const std::vector<float>& second) {
    if (first.size() != second.size()) return 0.0;
    double sum = 0.0;
    for (size_t i = 0; i < first.size(); ++i) {
        const double delta = static_cast<double>(first[i]) - static_cast<double>(second[i]);
        sum += delta * delta;
    }
    return std::sqrt(sum);
}

CTensor c_abi_input(std::vector<float>& values) {
    static constexpr std::array<int64_t, 3> shape{1, 512, 7};
    CTensor input{};
    input.name = "past_values";
    input.shape = shape.data();
    input.num_dims = shape.size();
    input.data_type = 0;
    input.data = values.data();
    input.data_size = values.size() * sizeof(float);
    return input;
}

int run_c_abi_forecast(decltype(&arise_plugin_backend_infer) infer,
                       decltype(&arise_plugin_free_output) free_output,
                       ARISEBackendHandle* backend, ARISEModelHandle* model,
                       std::vector<float>& input_values, std::vector<float>* forecast = nullptr) {
    auto input = c_abi_input(input_values);
    CTensor output{};
    const int result = infer(backend, model, &input, 1, &output, 1);
    if (result != 0) return result;
    if (forecast != nullptr) {
        const auto* values = static_cast<const float*>(output.data);
        forecast->assign(values, values + output.data_size / sizeof(float));
    }
    free_output(output.data);
    return 0;
}

} // namespace

TEST(TimeSeriesEngineTest, RunsRealPatchTSTOnObservedClimateSeries) {
    const auto model_path = patchtst_model_path();
    auto observed_values = read_jena_climate_fixture();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed_values.size(), kInputElements);

    ONNXEngine engine;
    const auto capabilities = engine.get_capabilities();
    EXPECT_TRUE(capabilities.supports_async);
    EXPECT_TRUE(capabilities.supports_batching);
    EXPECT_TRUE(capabilities.supports_quantization);
    EXPECT_NE(std::find(capabilities.supported_precisions.begin(), capabilities.supported_precisions.end(), DataType::Float32),
              capabilities.supported_precisions.end());

    auto loaded = engine.load_model("granite-patchtst-int8", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();
    const auto first = submit_and_wait(engine, handle.get(), observed_values);
    ASSERT_EQ(first.status, InferenceStatus::Completed);
    ASSERT_EQ(first.outputs.size(), 1U);
    const auto& output = first.outputs.front();
    EXPECT_EQ(output.name, "prediction_outputs");
    EXPECT_EQ(output.data_type, DataType::Float32);
    EXPECT_EQ(output.shape, (std::vector<int64_t>{1, 96, 7}));
    EXPECT_EQ(output.data.size_bytes(), kOutputElements * sizeof(float));
    const auto baseline_forecast = copy_forecast(first);
    ASSERT_EQ(baseline_forecast.size(), kOutputElements);
    EXPECT_TRUE(std::all_of(baseline_forecast.begin(), baseline_forecast.end(), [](float value) { return std::isfinite(value); }));
    EXPECT_GT(population_variance(baseline_forecast), 1.0e-8);
    const auto [minimum, maximum] = std::minmax_element(baseline_forecast.begin(), baseline_forecast.end());
    std::cout << std::fixed << std::setprecision(6)
              << "PatchTST observed-climate forecast: latency=" << first.latency_ms << " ms, range=[" << *minimum << ", " << *maximum
              << "], variance=" << population_variance(baseline_forecast) << ", first eight=";
    for (size_t i = 0; i < 8; ++i) std::cout << baseline_forecast[i] << (i == 7 ? '\n' : ',');

    const auto repeated = submit_and_wait(engine, handle.get(), observed_values);
    ASSERT_EQ(repeated.status, InferenceStatus::Completed);
    const auto repeated_forecast = copy_forecast(repeated);
    ASSERT_EQ(repeated_forecast.size(), baseline_forecast.size());
    EXPECT_LT(l2_difference(baseline_forecast, repeated_forecast), 1.0e-4);

    auto changed_values = observed_values;
    // This is a meaningful recent multi-channel regime shift, not a constant
    // offset that PatchTST's instance normalization can remove.
    for (size_t timestep = 448; timestep < 512; ++timestep) {
        for (size_t channel = 0; channel < 7; ++channel) {
            changed_values[timestep * 7 + channel] += static_cast<float>((timestep - 447) * (channel + 1)) * 0.15F;
        }
    }
    const auto shifted = submit_and_wait(engine, handle.get(), changed_values);
    ASSERT_EQ(shifted.status, InferenceStatus::Completed);
    const auto shifted_forecast = copy_forecast(shifted);
    ASSERT_EQ(shifted_forecast.size(), baseline_forecast.size());
    EXPECT_GT(l2_difference(baseline_forecast, shifted_forecast), 1.0e-3);
}

TEST(TimeSeriesEngineTest, AsyncControlTicksRemainBelow200msAndRepeatedInferenceIsRssStable) {
    const auto model_path = patchtst_model_path();
    auto observed_values = read_jena_climate_fixture();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed_values.size(), kInputElements);
    const size_t rss_before = process_rss_kib();
    ONNXEngine engine;
    auto loaded = engine.load_model("granite-patchtst-int8", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();

    InferenceRequest async_request;
    async_request.model_handle = handle.get();
    async_request.model_id = handle->get_id();
    async_request.inputs = {as_patchtst_input(observed_values)};
    const auto submitted = engine.submit(std::move(async_request));
    ASSERT_TRUE(submitted);
    double maximum_tick_ms = 0.0;
    InferenceStatus terminal_status = InferenceStatus::Pending;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        const auto tick_start = std::chrono::steady_clock::now();
        const auto polled = engine.poll(submitted.value());
        ASSERT_TRUE(polled);
        maximum_tick_ms = std::max(maximum_tick_ms,
                                   std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start).count());
        terminal_status = polled.value();
        if (terminal_status == InferenceStatus::Completed || terminal_status == InferenceStatus::Failed ||
            terminal_status == InferenceStatus::Cancelled) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(terminal_status, InferenceStatus::Completed);
    const auto warm_result = engine.wait(submitted.value(), std::chrono::seconds(1));
    ASSERT_TRUE(warm_result);
    ASSERT_EQ(warm_result.value().status, InferenceStatus::Completed);
    const size_t rss_after_warmup = process_rss_kib();
    for (size_t iteration = 0; iteration < 20; ++iteration) {
        const auto result = submit_and_wait(engine, handle.get(), observed_values);
        ASSERT_EQ(result.status, InferenceStatus::Completed);
        ASSERT_EQ(copy_forecast(result).size(), kOutputElements);
    }
    const size_t rss_after_repeated = process_rss_kib();
    const size_t repeated_growth = rss_after_repeated > rss_after_warmup ? rss_after_repeated - rss_after_warmup : 0;
    std::cout << "PatchTST async/RSS: before=" << rss_before << " KiB, warm=" << rss_after_warmup
              << " KiB, after 20 real forecasts=" << rss_after_repeated << " KiB, repeated growth=" << repeated_growth
              << " KiB, max control tick=" << maximum_tick_ms << " ms\n";
    EXPECT_LT(maximum_tick_ms, 200.0);
    EXPECT_LT(repeated_growth, 4096U);
}

TEST(TimeSeriesEngineTest, CancelsQueuedRealForecastBeforeExecution) {
    const auto model_path = patchtst_model_path();
    auto observed_values = read_jena_climate_fixture();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed_values.size(), kInputElements);
    ONNXEngine engine;
    auto loaded = engine.load_model("granite-patchtst-int8", model_path.string());
    ASSERT_TRUE(loaded);
    auto handle = std::move(loaded).value();

    const auto make_request = [&] {
        InferenceRequest request;
        request.model_handle = handle.get();
        request.model_id = handle->get_id();
        request.inputs = {as_patchtst_input(observed_values)};
        return request;
    };
    const auto first = engine.submit(make_request());
    const auto second = engine.submit(make_request());
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    ASSERT_TRUE(engine.cancel(second.value()));
    const auto cancelled = engine.wait(second.value(), std::chrono::seconds(1));
    ASSERT_TRUE(cancelled);
    EXPECT_EQ(cancelled.value().status, InferenceStatus::Cancelled);
    const auto completed = engine.wait(first.value(), std::chrono::seconds(15));
    ASSERT_TRUE(completed);
    EXPECT_EQ(completed.value().status, InferenceStatus::Completed);
}

TEST(TimeSeriesPluginTest, DynamicCAbiRoutesHandlesAndReturnsOwnedRealForecast) {
    const auto model_path = patchtst_model_path();
    const auto plugin_path = plugin_library_path();
    auto observed_values = read_jena_climate_fixture();
    ASSERT_FALSE(model_path.empty());
    ASSERT_FALSE(plugin_path.empty());
    ASSERT_EQ(observed_values.size(), kInputElements);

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
    ASSERT_NE(create, nullptr);
    ASSERT_NE(destroy, nullptr);
    ASSERT_NE(create_backend, nullptr);
    ASSERT_NE(destroy_backend, nullptr);
    ASSERT_NE(load_model, nullptr);
    ASSERT_NE(unload_model, nullptr);
    ASSERT_NE(infer, nullptr);
    ASSERT_NE(free_output, nullptr);

    ARISEPluginHandle* plugin = create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* primary = load_model(backend, "granite-patchtst-int8-primary", model_path.c_str());
    ARISEModelHandle* secondary = load_model(backend, "granite-patchtst-int8-secondary", model_path.c_str());
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(secondary, nullptr);

    auto input = c_abi_input(observed_values);
    CTensor output{};
    ASSERT_EQ(infer(backend, primary, &input, 1, &output, 1), 0);
    ASSERT_NE(output.data, nullptr);
    EXPECT_STREQ(output.name, "prediction_outputs");
    ASSERT_NE(output.shape, nullptr);
    EXPECT_EQ(output.num_dims, kOutputShape.size());
    EXPECT_TRUE(std::equal(kOutputShape.begin(), kOutputShape.end(), output.shape));
    EXPECT_EQ(output.data_type, 0);
    EXPECT_EQ(output.data_size, kOutputElements * sizeof(float));
    const auto* primary_values = static_cast<const float*>(output.data);
    std::vector<float> primary_forecast(primary_values, primary_values + kOutputElements);
    EXPECT_TRUE(std::all_of(primary_forecast.begin(), primary_forecast.end(), [](float value) { return std::isfinite(value); }));
    free_output(output.data);

    std::vector<float> secondary_forecast;
    ASSERT_EQ(run_c_abi_forecast(infer, free_output, backend, secondary, observed_values, &secondary_forecast), 0);
    EXPECT_LT(l2_difference(primary_forecast, secondary_forecast), 1.0e-4);

    auto invalid_shape = input;
    const std::array<int64_t, 3> invalid_dimensions{1, 511, 7};
    invalid_shape.shape = invalid_dimensions.data();
    CTensor invalid_output{};
    EXPECT_EQ(infer(backend, primary, &invalid_shape, 1, &invalid_output, 1), -1);

    unload_model(backend, secondary);
    unload_model(backend, primary);
    destroy_backend(backend);
    destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(TimeSeriesPluginInputTest, ProducesOwnedObservedSeriesWithRealPatchTSTSchema) {
    const auto fixture = jena_fixture_path();
    ASSERT_FALSE(fixture.empty());
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    const std::string config = "{\"source_path\":\"" + fixture.string() + "\"}";
    ASSERT_EQ(arise_plugin_configure(plugin, config.c_str()), 0);

    CWorkloadInputs inputs{};
    ASSERT_EQ(arise_plugin_create_workload_inputs(plugin, "granite-patchtst-int8", &inputs), 0);
    ASSERT_EQ(inputs.num_tensors, 1U);
    ASSERT_NE(inputs.tensors, nullptr);
    const CTensor& tensor = inputs.tensors[0];
    ASSERT_STREQ(tensor.name, "past_values");
    ASSERT_NE(tensor.shape, nullptr);
    EXPECT_EQ(std::vector<int64_t>(tensor.shape, tensor.shape + tensor.num_dims),
              (std::vector<int64_t>{1, 512, 7}));
    EXPECT_EQ(tensor.data_type, 0);
    ASSERT_NE(tensor.data, nullptr);
    ASSERT_EQ(tensor.data_size, kInputElements * sizeof(float));
    const auto* observed = static_cast<const float*>(tensor.data);
    EXPECT_TRUE(std::all_of(observed, observed + kInputElements, [](float value) { return std::isfinite(value); }));
    EXPECT_NEAR(observed[0], 996.52F, 1.0e-4F);

    arise_plugin_free_workload_inputs(&inputs);
    EXPECT_EQ(inputs.tensors, nullptr);
    EXPECT_EQ(inputs.num_tensors, 0U);
    arise_plugin_destroy(plugin);
}

TEST(TimeSeriesPluginTest, FrequencyDegradationReducesRealExecutionAndRecoveryRestoresAdmission) {
    const auto model_path = patchtst_model_path();
    auto observed_values = read_jena_climate_fixture();
    ASSERT_FALSE(model_path.empty());
    ASSERT_EQ(observed_values.size(), kInputElements);
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "granite-patchtst-int8", model_path.c_str());
    ASSERT_NE(model, nullptr);

    const auto count_executed = [&] {
        size_t executed = 0;
        for (size_t request = 0; request < 6; ++request) {
            const int result = run_c_abi_forecast(arise_plugin_backend_infer, arise_plugin_free_output,
                                                   backend, model, observed_values);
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
    EXPECT_EQ(run_c_abi_forecast(arise_plugin_backend_infer, arise_plugin_free_output,
                                 backend, model, observed_values), 0);
    std::cout << "PatchTST degradation cost: nominal=" << nominal_executed
              << " real model executions/6 requests; 2 Hz degraded=" << degraded_executed
              << "/6; recovery admitted the immediate next request\n";

    CStateGraph* graph = arise_plugin_get_graph(plugin);
    ASSERT_NE(graph, nullptr);
    ASSERT_EQ(graph->num_nodes, 4U);
    EXPECT_STREQ(graph->nodes[1].name, "REDUCE_INFERENCE_FREQUENCY");
    arise_plugin_free_graph(graph);
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(TimeSeriesPluginTest, MetricsDescribeActualPatchTSTOperations) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    CMetricDef* metrics = nullptr;
    ASSERT_EQ(arise_plugin_get_metrics(plugin, &metrics), 4U);
    ASSERT_NE(metrics, nullptr);
    EXPECT_STREQ(metrics[0].name, "forecast_latency_ms");
    EXPECT_STREQ(metrics[1].name, "forecasts_per_sec");
    EXPECT_STREQ(metrics[2].name, "input_history_length");
    EXPECT_STREQ(metrics[3].name, "forecast_horizon");
    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(plugin);
}
