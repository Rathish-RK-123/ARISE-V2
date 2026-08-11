#include <gtest/gtest.h>
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

TEST(NLPEngineTest, RunsBERTInferenceAndClassificationLogits) {
    ONNXEngine engine;
    std::string model_path = "tests/fixtures/bert_model.onnx";
    if (!std::filesystem::exists(model_path)) {
        model_path = "../tests/fixtures/bert_model.onnx";
    }
    if (!std::filesystem::exists(model_path)) {
        model_path = "../../tests/fixtures/bert_model.onnx";
    }
    ASSERT_TRUE(std::filesystem::exists(model_path));

    auto model_res = engine.load_model("bert-tiny", model_path);
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    std::vector<int32_t> input_ids_buf(128, 101); // 128 BERT token IDs
    std::vector<int32_t> attn_mask_buf(128, 1);   // 128 attention mask bits

    Tensor input_ids_t;
    input_ids_t.name = "input_ids";
    input_ids_t.shape = {1, 128};
    input_ids_t.data_type = DataType::Int32;
    input_ids_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(input_ids_buf.data()), input_ids_buf.size() * sizeof(int32_t));

    Tensor attn_mask_t;
    attn_mask_t.name = "attention_mask";
    attn_mask_t.shape = {1, 128};
    attn_mask_t.data_type = DataType::Int32;
    attn_mask_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(attn_mask_buf.data()), attn_mask_buf.size() * sizeof(int32_t));

    Tensor logits_t;
    logits_t.name = "logits";
    logits_t.shape = {1, 2};
    logits_t.data_type = DataType::Float32;
    std::vector<float> logits_buf(2, 0.0f);
    logits_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(logits_buf.data()), logits_buf.size() * sizeof(float));

    std::vector<Tensor> inputs = {input_ids_t, attn_mask_t};
    std::vector<Tensor> outputs = {logits_t};

    auto infer_res = engine.infer(handle.get(), inputs, outputs);
    ASSERT_TRUE(bool(infer_res));

    EXPECT_EQ(outputs[0].shape[0], 1);
    EXPECT_EQ(outputs[0].shape[1], 2);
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
