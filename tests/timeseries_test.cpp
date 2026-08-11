#include <gtest/gtest.h>
#include "arise/backend/onnx_engine.hpp"
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <vector>

using namespace arise;
using namespace arise::backend;
using namespace arise::wal;

TEST(TimeSeriesEngineTest, ForecastsSequentialData) {
    ONNXEngine engine;
    std::string model_path = "tests/fixtures/timeseries_model.onnx";
    if (!std::filesystem::exists(model_path)) {
        model_path = "../tests/fixtures/timeseries_model.onnx";
    }
    if (!std::filesystem::exists(model_path)) {
        model_path = "../../tests/fixtures/timeseries_model.onnx";
    }
    ASSERT_TRUE(std::filesystem::exists(model_path));

    auto model_res = engine.load_model("ts-forecast", model_path);
    if (!model_res) {
        std::cerr << "TimeSeries ONNX error: " << model_res.error().what() << std::endl;
    }
    ASSERT_TRUE(bool(model_res));
    auto handle = std::move(model_res.value());

    std::vector<float> seq_buf(24, 1.5f);
    Tensor seq_t;
    seq_t.name = "sequence";
    seq_t.shape = {1, 24};
    seq_t.data_type = DataType::Float32;
    seq_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(seq_buf.data()), seq_buf.size() * sizeof(float));

    Tensor forecast_t;
    forecast_t.name = "forecast";
    forecast_t.shape = {1, 6};
    forecast_t.data_type = DataType::Float32;
    std::vector<float> forecast_buf(6, 0.0f);
    forecast_t.data = std::span<uint8_t>(reinterpret_cast<uint8_t*>(forecast_buf.data()), forecast_buf.size() * sizeof(float));

    std::vector<Tensor> inputs = {seq_t};
    std::vector<Tensor> outputs = {forecast_t};

    auto infer_res = engine.infer(handle.get(), inputs, outputs);
    ASSERT_TRUE(bool(infer_res));

    EXPECT_EQ(outputs[0].shape[0], 1);
    EXPECT_EQ(outputs[0].shape[1], 6);
}

TEST(TimeSeriesPluginTest, ManifestAndMetrics) {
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
    EXPECT_STREQ(metrics[0].name, "mape_inverse");
    EXPECT_STREQ(metrics[1].name, "forecasts_per_sec");

    arise_plugin_free_metrics(metrics);
    arise_plugin_destroy(handle);
}
