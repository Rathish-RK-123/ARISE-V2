#include <gtest/gtest.h>

#include "arise/wal/plugin_manager.hpp"

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct InputCase {
    const char* workload_type;
    std::string configuration;
    const char* model_id;
    size_t tensor_count;
    arise::backend::DataType data_type;
};

std::string json_path(const char* field, const fs::path& path) {
    return "{\"" + std::string(field) + "\":\"" + path.string() + "\"}";
}

} // namespace

TEST(PluginInputContractTest, EveryBuiltDomainPluginExportsAndProducesOwnedInputs) {
    const fs::path source_root{ARISE_SOURCE_DIR};
    const fs::path fixtures = source_root / "tests" / "fixtures";
    const fs::path plugin_dir{ARISE_PLUGIN_DIR};
    ASSERT_TRUE(fs::is_directory(plugin_dir));

    auto logger = std::make_shared<arise::Logger>(arise::LogLevel::trace);
    arise::wal::PluginManager manager(logger);
    manager.discover_plugins(plugin_dir.string());

    const std::vector<InputCase> cases{
#ifdef HAS_WHISPER
        {"SpeechRecognition", json_path("audio_path", fixtures / "sample_audio.wav"), "ggml-tiny", 1, arise::backend::DataType::UInt8},
#endif
        {"TextToSpeech", "{\"text\":\"ARISE text input ownership test.\"}", "espeak", 1, arise::backend::DataType::UInt8},
        {"NaturalLanguageProcessing", "{\"text\":\"ARISE validates plugin-owned NLP text.\"}", "distilbert", 1, arise::backend::DataType::UTF8},
        {"TimeSeriesForecasting", json_path("source_path", fixtures / "timeseries_jena_climate_512x7.csv"), "patchtst", 1, arise::backend::DataType::Float32},
        {"AnomalyDetection", json_path("observations_path", fixtures / "anomaly_jena_climate_vectors.csv"), "isolation_forest", 1, arise::backend::DataType::Float32},
        {"ReinforcementLearning", json_path("state_path", fixtures / "rl_go1_velocity_states.csv"), "go1_policy", 1, arise::backend::DataType::Float32},
        {"RoboticsWorkloadAbstraction", json_path("state_path", fixtures / "rl_go1_velocity_states.csv"), "robot_state", 1, arise::backend::DataType::Float32},
        {"SensorFusion", json_path("streams_path", fixtures / "sensor_fusion_streams.csv"), "weighted_fusion", 3, arise::backend::DataType::Float32},
    };

    for (const auto& input_case : cases) {
        SCOPED_TRACE(input_case.workload_type);
        auto plugin = manager.activate_plugin(input_case.workload_type);
        ASSERT_NE(plugin, nullptr);
        ASSERT_TRUE(plugin->configure(input_case.configuration));
        const auto provider = plugin->workload_input_provider();
        ASSERT_TRUE(provider.has_value());
        arise::ModelSpec model;
        model.id = input_case.model_id;
        const auto inputs = (*provider)(model);
        ASSERT_TRUE(inputs);
        ASSERT_EQ(inputs.value().size(), input_case.tensor_count);
        for (const auto& input : inputs.value()) {
            EXPECT_EQ(input.data_type, input_case.data_type);
            EXPECT_FALSE(input.name.empty());
            EXPECT_FALSE(input.shape.empty());
            EXPECT_NE(input.data.data(), nullptr);
            EXPECT_GT(input.data.size_bytes(), 0U);
        }
    }
}

TEST(PluginOutputBridgeTest, TransfersEveryDeclaredPluginOutput) {
    const fs::path source_root{ARISE_SOURCE_DIR};
    const fs::path fixtures = source_root / "tests" / "fixtures";
    const fs::path plugin_dir{ARISE_PLUGIN_DIR};

    struct OutputCase {
        const char* workload_type;
        std::string configuration;
        const char* backend;
        const char* model_id;
        const char* model_path;
        size_t output_count;
    };

    const std::vector<OutputCase> cases{
        {"AnomalyDetection", json_path("observations_path", fixtures / "anomaly_jena_climate_vectors.csv"),
         "ONNX", "isolation-forest", "/var/lib/arise/models/anomaly/jena-isolation-forest.onnx", 3},
        {"SensorFusion", json_path("streams_path", fixtures / "sensor_fusion_streams.csv"),
         "WeightedFusionCPU", "weighted-fusion", "/var/lib/arise/models/sensor_fusion/weighted_fusion_v1.json", 3},
    };

    auto logger = std::make_shared<arise::Logger>(arise::LogLevel::trace);
    arise::wal::PluginManager manager(logger);
    manager.discover_plugins(plugin_dir.string());

    for (const auto& output_case : cases) {
        SCOPED_TRACE(output_case.workload_type);
        auto plugin = manager.activate_plugin(output_case.workload_type);
        ASSERT_NE(plugin, nullptr);
        ASSERT_TRUE(plugin->configure(output_case.configuration));
        auto backend = plugin->create_backend(output_case.backend);
        ASSERT_NE(backend, nullptr);
        auto model = backend->load_model(output_case.model_id, output_case.model_path);
        ASSERT_TRUE(model);
        const auto provider = plugin->workload_input_provider();
        ASSERT_TRUE(provider.has_value());
        arise::ModelSpec spec;
        spec.id = output_case.model_id;
        const auto inputs = (*provider)(spec);
        ASSERT_TRUE(inputs);

        arise::backend::InferenceRequest request;
        request.model_id = output_case.model_id;
        request.model_handle = model.value().get();
        request.inputs = inputs.value();
        const auto submitted = backend->submit(std::move(request));
        ASSERT_TRUE(submitted);
        const auto completed = backend->wait(submitted.value(), std::chrono::seconds(30));
        ASSERT_TRUE(completed);
        ASSERT_EQ(completed.value().status, arise::backend::InferenceStatus::Completed);
        ASSERT_EQ(completed.value().outputs.size(), output_case.output_count);
        for (const auto& output : completed.value().outputs) {
            EXPECT_FALSE(output.name.empty());
            EXPECT_FALSE(output.shape.empty());
            EXPECT_NE(output.data.data(), nullptr);
            EXPECT_GT(output.data.size_bytes(), 0U);
        }
    }
}
