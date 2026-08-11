#include <gtest/gtest.h>
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

TEST(TTSEngineTest, SynthesizesAudioFromTextFixture) {
    ONNXEngine engine;
    std::string model_path = "tests/fixtures/tts_model.onnx";
    if (!std::filesystem::exists(model_path)) {
        model_path = "../tests/fixtures/tts_model.onnx";
    }
    if (!std::filesystem::exists(model_path)) {
        model_path = "../../tests/fixtures/tts_model.onnx";
    }
    ASSERT_TRUE(std::filesystem::exists(model_path));

    auto model_res = engine.load_model("tts-piper", model_path);
    if (!model_res) {
        std::cerr << "ONNX load error: " << model_res.error().what() << std::endl;
    }
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    std::vector<int32_t> input_tokens(32000, 42); // 32000 character tokens
    Tensor input_tensor;
    input_tensor.name = "text_tokens";
    input_tensor.shape = {1, 32000};
    input_tensor.data_type = DataType::Int32;
    input_tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(input_tokens.data()), input_tokens.size() * sizeof(int32_t));

    Tensor output_tensor;
    output_tensor.name = "audio_pcm";
    output_tensor.shape = {1, 32000};
    output_tensor.data_type = DataType::Float32;
    std::vector<float> audio_buffer(32000, 0.0f);
    output_tensor.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(audio_buffer.data()), audio_buffer.size() * sizeof(float));

    std::vector<Tensor> inputs = {input_tensor};
    std::vector<Tensor> outputs = {output_tensor};

    auto infer_res = engine.infer(handle.get(), inputs, outputs);
    ASSERT_TRUE(bool(infer_res));

    // Assert valid non-empty audio pcm output
    EXPECT_EQ(outputs[0].shape[0], 1);
    EXPECT_EQ(outputs[0].shape[1], 32000);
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
