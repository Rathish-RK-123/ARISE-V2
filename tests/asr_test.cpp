#include <gtest/gtest.h>
#include "arise/backend/whisper_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <fstream>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

TEST(WhisperEngineTest, CapabilityDiscovery) {
    WhisperEngine engine;
    auto caps = engine.get_capabilities();
    EXPECT_TRUE(caps.supports_async);
    EXPECT_TRUE(caps.supports_streaming);
    EXPECT_FALSE(caps.supported_tensor_formats.empty());
}

TEST(WhisperEngineTest, RealAudioInferenceAndTranscription) {
    WhisperEngine engine;
    std::string audio_path = "tests/fixtures/sample_audio.wav";
    if (!std::filesystem::exists(audio_path)) {
        audio_path = "../tests/fixtures/sample_audio.wav";
    }
    if (!std::filesystem::exists(audio_path)) {
        audio_path = "../../tests/fixtures/sample_audio.wav";
    }
    ASSERT_TRUE(std::filesystem::exists(audio_path));
    auto model_res = engine.load_model("whisper-base", audio_path);
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    std::ifstream wav_file(audio_path, std::ios::binary);
    ASSERT_TRUE(wav_file.is_open());
    std::vector<uint8_t> audio_bytes((std::istreambuf_iterator<char>(wav_file)), std::istreambuf_iterator<char>());

    Tensor audio_tensor;
    audio_tensor.name = "pcm16k";
    audio_tensor.shape = {1, static_cast<int64_t>(audio_bytes.size() / sizeof(float))};
    audio_tensor.data_type = DataType::Float32;
    audio_tensor.data = std::span<uint8_t>(audio_bytes.data(), audio_bytes.size());

    InferenceRequest req;
    req.model_handle = handle.get();
    req.model_id = handle->get_id();
    req.inputs = {audio_tensor};

    auto sub_res = engine.submit(std::move(req));
    ASSERT_TRUE(bool(sub_res));

    auto result_res = engine.wait(sub_res.value(), std::chrono::seconds(5));
    ASSERT_TRUE(bool(result_res));

    const auto& res = result_res.value();
    EXPECT_EQ(res.status, InferenceStatus::Completed);
    ASSERT_FALSE(res.outputs.empty());

    std::string transcript(reinterpret_cast<const char*>(res.outputs[0].data.data()), res.outputs[0].data.size_bytes());
    EXPECT_TRUE(!transcript.empty());
    EXPECT_TRUE(res.diagnostics.count("rtf") > 0);
}

TEST(ASRPluginTest, ManifestAndMetrics) {
    auto logger = std::make_shared<Logger>();
    PluginManager pm(logger);
    pm.discover_plugins(".");
    pm.discover_plugins("build");
    pm.discover_plugins("..");

    auto plugin = pm.activate_plugin("SpeechRecognition");
    ASSERT_NE(plugin, nullptr);

    // Test ASR C-ABI metrics directly
    ARISEPluginHandle* handle = arise_plugin_create();
    ASSERT_NE(handle, nullptr);

    CMetricDef* metrics = nullptr;
    size_t count = arise_plugin_get_metrics(handle, &metrics);
    EXPECT_EQ(count, 3);
    EXPECT_STREQ(metrics[0].name, "wer_inverse");
    EXPECT_STREQ(metrics[1].name, "rtf");
    EXPECT_STREQ(metrics[2].name, "latency_ms");

    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(handle);
}
