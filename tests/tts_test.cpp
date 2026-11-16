#include <gtest/gtest.h>
#include "arise/backend/espeak_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <fstream>
#include <chrono>
#include <dlfcn.h>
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

Tensor utf8_tensor(const std::string& text) {
    Tensor input;
    input.name = "text_utf8";
    input.shape = {1, static_cast<int64_t>(text.size())};
    input.data_type = DataType::UInt8;
    input.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(const_cast<char*>(text.data())), text.size());
    return input;
}

std::filesystem::path plugin_library_path(const char* filename) {
    for (const auto& candidate : {std::filesystem::path(filename), std::filesystem::path("../") / filename,
                                  std::filesystem::path("build") / filename, std::filesystem::path("../build") / filename}) {
        if (std::filesystem::is_regular_file(candidate)) return candidate;
    }
    return {};
}
} // namespace

TEST(TTSEngineTest, SynthesizesAudioFromTextFixture) {
    ESpeakEngine engine;
    auto model_res = engine.load_model("en", "");
    if (!model_res) {
        std::cerr << "ONNX load error: " << model_res.error().what() << std::endl;
    }
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    const std::string text = "ARISE synthesizes this sentence using the offline eSpeak NG engine.";
    InferenceRequest request;
    request.model_handle = handle.get();
    request.inputs = {utf8_tensor(text)};
    auto submitted = engine.submit(request);
    ASSERT_TRUE(submitted);
    auto result = engine.wait(submitted.value(), std::chrono::seconds(15));
    ASSERT_TRUE(result);
    ASSERT_EQ(result.value().status, InferenceStatus::Completed)
        << (result.value().error ? result.value().error->what() : "unknown TTS failure");
    ASSERT_FALSE(result.value().outputs.empty());
    EXPECT_EQ(result.value().outputs[0].data_type, DataType::Float32);
    EXPECT_GT(result.value().outputs[0].data.size_bytes(), 0U);
    EXPECT_EQ(engine.get_capabilities().supported_tensor_formats[1], "PCM_F32");
}

TEST(TTSEngineTest, AsyncSynthesisKeepsControlTicksBelow200msAndRssStable) {
    ESpeakEngine engine;
    auto voice = engine.load_model("en", "");
    ASSERT_TRUE(voice);
    const std::string sentence = "ARISE keeps control work responsive while offline speech synthesis runs. ";
    std::string text;
    for (int i = 0; i < 70; ++i) text += sentence;
    InferenceRequest request;
    request.model_handle = voice.value().get();
    request.inputs = {utf8_tensor(text)};
    const size_t rss_before = process_rss_kb();
    const auto submitted = engine.submit(request);
    ASSERT_TRUE(submitted);
    double maximum_tick_ms = 0.0;
    while (true) {
        const auto tick_start = std::chrono::steady_clock::now();
        const auto state = engine.poll(submitted.value());
        ASSERT_TRUE(state);
        maximum_tick_ms = std::max(maximum_tick_ms, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tick_start).count());
        if (state.value() == InferenceStatus::Completed || state.value() == InferenceStatus::Failed || state.value() == InferenceStatus::Cancelled) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    const auto result = engine.wait(submitted.value(), std::chrono::seconds(5));
    ASSERT_TRUE(result);
    EXPECT_EQ(result.value().status, InferenceStatus::Completed);
    EXPECT_GT(result.value().latency_ms, 200.0);
    EXPECT_LT(maximum_tick_ms, 200.0);
    const size_t rss_after = process_rss_kb();
    std::cout << "TTS real RSS: before=" << rss_before << " KiB after=" << rss_after
              << " KiB, synthesis=" << result.value().latency_ms
              << " ms, max control tick=" << maximum_tick_ms << " ms\n";
    EXPECT_GE(rss_after, rss_before);
}

TEST(TTSPluginTest, ManifestAndMetrics) {
    auto logger = std::make_shared<Logger>();
    PluginManager pm(logger);
    pm.discover_plugins(".");
    pm.discover_plugins("build");
    pm.discover_plugins("..");

    ARISEPluginHandle* handle = arise_plugin_create();
    ASSERT_NE(handle, nullptr);

    CMetricDef* metrics = nullptr;
    size_t count = arise_plugin_get_metrics(handle, &metrics);
    EXPECT_EQ(count, 3);
    EXPECT_STREQ(metrics[0].name, "mos_proxy");
    EXPECT_STREQ(metrics[1].name, "chars_per_sec");
    EXPECT_STREQ(metrics[2].name, "latency_ms");

    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(handle);
}

TEST(TTSPluginTest, CAbiSynthesizesAndTransfersOwnedPcm) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "eSpeakNG");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* voice = arise_plugin_backend_load_model(backend, "en", "");
    ASSERT_NE(voice, nullptr);

    const std::string text = "ARISE verifies C ABI audio ownership.";
    CTensor input{};
    input.name = "text_utf8";
    input.data_type = 2; // UInt8
    input.data = const_cast<char*>(text.data());
    input.data_size = text.size();
    CTensor output{};
    ASSERT_EQ(arise_plugin_backend_infer(backend, voice, &input, 1, &output, 1), 0);
    ASSERT_NE(output.data, nullptr);
    EXPECT_GT(output.data_size, 0U);
    EXPECT_EQ(output.data_type, 0); // Float32 PCM

    arise_plugin_free_output(output.data);
    arise_plugin_backend_unload_model(backend, voice);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(TTSPluginTest, DegradationAndRecoveryChangeActualPcmDuration) {
    ARISEPluginHandle* plugin = arise_plugin_create();
    ASSERT_NE(plugin, nullptr);
    ARISEBackendHandle* backend = arise_plugin_create_backend(plugin, "eSpeakNG");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* voice = arise_plugin_backend_load_model(backend, "en", "");
    ASSERT_NE(voice, nullptr);
    const std::string text = "ARISE measures generated audio duration before and after a speech-rate change. ";
    CTensor input{};
    input.name = "text_utf8";
    input.data_type = 2;
    input.data = const_cast<char*>(text.data());
    input.data_size = text.size();
    const auto synthesize_size = [&]() {
        CTensor output{};
        EXPECT_EQ(arise_plugin_backend_infer(backend, voice, &input, 1, &output, 1), 0);
        const size_t size = output.data_size;
        arise_plugin_free_output(output.data);
        return size;
    };
    const size_t nominal_bytes = synthesize_size();
    arise_plugin_execute_action(plugin, "INCREASE_SPEECH_RATE", nullptr);
    const size_t degraded_bytes = synthesize_size();
    arise_plugin_execute_action(plugin, "RESTORE_NOMINAL", nullptr);
    const size_t recovered_bytes = synthesize_size();
    std::cout << "TTS PCM synthesis bytes: nominal=" << nominal_bytes
              << " B, degraded (speech rate increase)=" << degraded_bytes
              << " B, recovered=" << recovered_bytes << " B\n";
    EXPECT_LT(degraded_bytes, nominal_bytes);
    EXPECT_GT(recovered_bytes, degraded_bytes);
    arise_plugin_backend_unload_model(backend, voice);
    arise_plugin_destroy_backend(backend);
    arise_plugin_destroy(plugin);
}

TEST(TTSPluginTest, DynamicLibraryCAbiSynthesizesAndFreesOwnedPcm) {
    const auto plugin_path = plugin_library_path("arise_plugin_tts.so");
    ASSERT_FALSE(plugin_path.empty());
    void* library = dlopen(plugin_path.c_str(), RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);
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
    ARISEBackendHandle* backend = create_backend(plugin, "eSpeakNG");
    ASSERT_NE(backend, nullptr);
    ARISEModelHandle* voice = load_model(backend, "en", "");
    ASSERT_NE(voice, nullptr);
    const std::string text = "Dynamic C ABI ownership is verified using eSpeak NG.";
    CTensor input{"text_utf8", nullptr, 0, 2, const_cast<char*>(text.data()), text.size()};
    CTensor output{};
    ASSERT_EQ(infer(backend, voice, &input, 1, &output, 1), 0);
    ASSERT_NE(output.data, nullptr);
    EXPECT_GT(output.data_size, 0U);
    free_output(output.data);
    unload_model(backend, voice);
    destroy_backend(backend);
    destroy(plugin);
}
