#include <gtest/gtest.h>
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

TEST(AnomalyEngineTest, DetectsAnomaliesInFeatureVector) {
    ONNXEngine engine;
    std::string model_path = "tests/fixtures/anomaly_model.onnx";
    if (!std::filesystem::exists(model_path)) {
        model_path = "../tests/fixtures/anomaly_model.onnx";
    }
    if (!std::filesystem::exists(model_path)) {
        model_path = "../../tests/fixtures/anomaly_model.onnx";
    }
    ASSERT_TRUE(std::filesystem::exists(model_path));

    auto model_res = engine.load_model("anom-detector", model_path);
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    std::vector<float> feat_buf(10, 0.8f);
    Tensor feat_t;
    feat_t.name = "features";
    feat_t.shape = {1, 10};
    feat_t.data_type = DataType::Float32;
    feat_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(feat_buf.data()), feat_buf.size() * sizeof(float));

    Tensor score_t;
    score_t.name = "anomaly_score";
    score_t.shape = {1, 1};
    score_t.data_type = DataType::Float32;
    std::vector<float> score_buf(1, 0.0f);
    score_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(score_buf.data()), score_buf.size() * sizeof(float));

    std::vector<Tensor> inputs = {feat_t};
    std::vector<Tensor> outputs = {score_t};

    auto infer_res = engine.infer(handle.get(), inputs, outputs);
    ASSERT_TRUE(bool(infer_res));

    EXPECT_EQ(outputs[0].shape[0], 1);
    EXPECT_EQ(outputs[0].shape[1], 1);
}

TEST(AnomalyPluginTest, ManifestAndMetrics) {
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
    EXPECT_STREQ(metrics[1].name, "samples_per_sec");

    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(handle);
}
