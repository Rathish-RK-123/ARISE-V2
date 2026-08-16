#include <gtest/gtest.h>
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <dlfcn.h>
#include <thread>
#include <iostream>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

namespace {
size_t process_rss_kb() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored = 0;
    size_t rss_pages = 0;
    if (!(statm >> ignored >> rss_pages)) return 0;
    return rss_pages * 4;
}

Tensor int64_tensor(std::string name, std::vector<int64_t>& values) {
    Tensor tensor;
    tensor.name = std::move(name);
    tensor.shape = {1, static_cast<int64_t>(values.size())};
    tensor.data_type = DataType::Int64;
    tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(values.data()), values.size() * sizeof(int64_t));
    return tensor;
}

std::filesystem::path nlp_model_path() {
    for (const auto& candidate : {std::filesystem::path("models/nlp/distilbert-sst2-int8.onnx"),
                                  std::filesystem::path("../models/nlp/distilbert-sst2-int8.onnx"),
                                  std::filesystem::path("../../models/nlp/distilbert-sst2-int8.onnx")}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}

std::filesystem::path plugin_library_path(const char* filename) {
    for (const auto& candidate : {std::filesystem::path(filename), std::filesystem::path("../") / filename,
                                  std::filesystem::path("build") / filename, std::filesystem::path("../build") / filename}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}
} // namespace

TEST(NLPEngineTest, RunsTrainedSentimentInferenceFromUtf8Text) {
    const auto model_path = nlp_model_path();
    ASSERT_FALSE(model_path.empty());
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "distilbert-sst2-int8", model_path.c_str());
    ASSERT_NE(model, nullptr);
    const std::string text = "this movie is wonderful and inspiring";
    CTensor input{};
    input.name = "text_utf8";
    input.data_type = 5; // UTF-8 input is tokenized by the plugin.
    input.data = const_cast<char*>(text.data());
    input.data_size = text.size();
    CTensor output{};
    ASSERT_EQ(arise_plugin_backend_infer(backend, model, &input, 1, &output, 1), 0);
    ASSERT_EQ(output.data_size, 2 * sizeof(float));
    const auto* logits = static_cast<const float*>(output.data);
    EXPECT_GT(logits[1], logits[0]) << "positive SST-2 text must score positive";
    arise_plugin_free_output(output.data);
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(NLPPluginLifecycleTest, CreatesAndDestroysCAbiBackendWithoutModelOrInference) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(NLPPluginLifecycleTest, CreatesLoadsInfersAndDestroysCAbiResources) {
    const auto model_path = nlp_model_path();
    ASSERT_FALSE(model_path.empty());
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "distilbert-sst2-int8", model_path.c_str());
    ASSERT_NE(model, nullptr);
    const std::string text = "this movie is wonderful and inspiring";
    CTensor input{"text_utf8", nullptr, 0, 5, const_cast<char*>(text.data()), text.size()};
    CTensor output{};
    ASSERT_EQ(arise_plugin_backend_infer(backend, model, &input, 1, &output, 1), 0);
    ASSERT_NE(output.data, nullptr);
    arise_plugin_free_output(output.data);
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(NLPEngineTest, AsyncOnnxInferenceKeepsControlTicksBelow200msAndMeasuresRss) {
    const auto model_path = nlp_model_path();
    ASSERT_FALSE(model_path.empty());
    ONNXEngine engine;
    const auto capabilities = engine.get_capabilities();
    EXPECT_TRUE(capabilities.supports_async);
    EXPECT_NE(std::find(capabilities.supported_precisions.begin(), capabilities.supported_precisions.end(), DataType::Int64), capabilities.supported_precisions.end());
    auto model = engine.load_model("distilbert-sst2-int8", model_path.string());
    ASSERT_TRUE(model);
    // [CLS] this movie is wonderful and inspiring [SEP], using the checked-in
    // vocabulary. These are model inputs, not a simulated NLP result.
    std::vector<int64_t> input_ids{101, 2023, 3185, 2003, 6919, 1998, 18988, 102};
    std::vector<int64_t> attention_mask(input_ids.size(), 1);
    InferenceRequest request;
    request.model_handle = model.value().get();
    request.model_id = model.value()->get_id();
    request.inputs = {int64_tensor("input_ids", input_ids), int64_tensor("attention_mask", attention_mask)};
    const size_t rss_before = process_rss_kb();
    const auto submitted = engine.submit(std::move(request));
    ASSERT_TRUE(submitted);
    double maximum_tick_ms = 0.0;
    for (;;) {
        const auto tick_start = std::chrono::steady_clock::now();
        const auto state = engine.poll(submitted.value());
        ASSERT_TRUE(state);
        maximum_tick_ms = std::max(maximum_tick_ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start).count());
        if (state.value() == InferenceStatus::Completed || state.value() == InferenceStatus::Failed || state.value() == InferenceStatus::Cancelled) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    const auto completed = engine.wait(submitted.value(), std::chrono::seconds(5));
    ASSERT_TRUE(completed);
    ASSERT_EQ(completed.value().status, InferenceStatus::Completed);
    ASSERT_EQ(completed.value().outputs.size(), 1U);
    const size_t rss_after = process_rss_kb();
    std::cout << "NLP real RSS: before=" << rss_before << " KiB after=" << rss_after
              << " KiB, max control tick=" << maximum_tick_ms << " ms\n";
    EXPECT_LT(maximum_tick_ms, 200.0);
    EXPECT_GE(rss_after, rss_before);
}

TEST(NLPPluginTest, TruncationLeverAndRecoveryChangeTheRealModelInput) {
    const auto model_path = nlp_model_path();
    ASSERT_FALSE(model_path.empty());
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "ONNX");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* model = arise_plugin_backend_load_model(backend, "distilbert-sst2-int8", model_path.c_str());
    ASSERT_NE(model, nullptr);
    std::string text;
    for (int i = 0; i < 110; ++i) text += "this ";
    text += "movie is wonderful and inspiring";
    CTensor input{};
    input.name = "text_utf8";
    input.data_type = 5;
    input.data = text.data();
    input.data_size = text.size();
    const auto infer_logits = [&]() {
        CTensor output{};
        const auto start = std::chrono::steady_clock::now();
        EXPECT_EQ(arise_plugin_backend_infer(backend, model, &input, 1, &output, 1), 0);
        const double latency = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        std::vector<float> logits(static_cast<float*>(output.data), static_cast<float*>(output.data) + output.data_size / sizeof(float));
        arise_plugin_free_output(output.data);
        return std::pair{std::move(logits), latency};
    };
    const auto [nominal_logits, nominal_latency_ms] = infer_logits();
    arise_plugin_execute_action(plugin, "TRUNCATE_MAX_SEQ_LEN", nullptr);
    const auto [truncated_logits, truncated_latency_ms] = infer_logits();
    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    const auto [recovered_logits, recovered_latency_ms] = infer_logits();
    ASSERT_EQ(nominal_logits.size(), 2U);
    EXPECT_NE(nominal_logits, truncated_logits);
    EXPECT_EQ(nominal_logits, recovered_logits);
    std::cout << "NLP sequence-cost measurement: 128-token=" << nominal_latency_ms
              << " ms, 32-token=" << truncated_latency_ms
              << " ms, recovered=" << recovered_latency_ms << " ms\n";
    arise_plugin_backend_unload_model(backend, model);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(NLPPluginTest, DynamicLibraryCAbiTokenizesAndFreesOwnedLogits) {
    const auto model_path = nlp_model_path();
    const auto plugin_path = plugin_library_path("arise_plugin_nlp.so");
    ASSERT_FALSE(model_path.empty());
    ASSERT_FALSE(plugin_path.empty());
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
    ARISEModelHandle* model = load_model(backend, "distilbert-sst2-int8", model_path.c_str());
    ASSERT_NE(model, nullptr);
    const std::string text = "this movie is wonderful and inspiring";
    CTensor input{"text_utf8", nullptr, 0, 5, const_cast<char*>(text.data()), text.size()};
    CTensor output{};
    ASSERT_EQ(infer(backend, model, &input, 1, &output, 1), 0);
    ASSERT_EQ(output.data_size, 2 * sizeof(float));
    const auto* logits = static_cast<const float*>(output.data);
    EXPECT_GT(logits[1], logits[0]);
    free_output(output.data);
    unload_model(backend, model);
    destroy_backend(backend);
    destroy(plugin);
    EXPECT_EQ(dlclose(library), 0);
}

TEST(NLPPluginTest, ManifestAndMetrics) {
    auto logger = std::make_shared<Logger>();
    PluginManager pm(logger);
    pm.discover_plugins(".");
    pm.discover_plugins("build");
    pm.discover_plugins("..");

    ARISEPluginHandle* handle = arise_plugin_create();
    ASSERT_NE(handle, nullptr);

    CMetricDef* metrics = nullptr;
    size_t count = arise_plugin_get_metrics(handle, &metrics);
    EXPECT_EQ(count, 2);
    EXPECT_STREQ(metrics[0].name, "f1_score");
    EXPECT_STREQ(metrics[1].name, "inferences_per_sec");

    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(handle);
}
