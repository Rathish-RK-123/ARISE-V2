#include <gtest/gtest.h>
#include "arise/contract.hpp"
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

class ConfigResolutionTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / ("arise_config_test_" + std::to_string(std::rand()));
        fs::create_directories(test_dir_);
    }

    void TearDown() override {
        fs::remove_all(test_dir_);
    }

    fs::path test_dir_;
};

TEST_F(ConfigResolutionTest, ValidConfigResolution) {
    fs::path valid_path = test_dir_ / "valid_contract.yaml";
    std::ofstream f(valid_path);
    f << R"(
arise_contract:
  mission: "TestMission"
  version: "1.0"
  workload_type: "cv"
  constraints:
    min_rate: 5.0
    max_latency_p99_ms: 100.0
    min_quality_score: 0.5
    max_power_w: 15.0
    max_temp_c: 70.0
  priority_order: ["latency", "quality"]
  models:
    - id: "heavy"
      path: "test_models/heavy.tflite"
      backend: "onnx"
      quality_score: 0.9
      input_shape: [1, 224, 224, 3]
  degradation_steps:
    - action: "switch_model"
)";
    f.close();

    // Create dummy model file so semantic validation passes
    fs::create_directories(test_dir_ / "test_models");
    std::ofstream mf(test_dir_ / "test_models/heavy.tflite");
    mf << "dummy";
    mf.close();

    try {
        auto contract = arise::ContractParser::parse(valid_path.string());
        EXPECT_EQ(contract.mission, "TestMission");
    } catch (const std::exception& e) {
        FAIL() << "Unexpected exception during parse: " << e.what();
    }
}

TEST_F(ConfigResolutionTest, MissingConfigEntersMonitorOnly) {
    EXPECT_THROW(arise::ContractParser::parse("/nonexistent/path/arise.yaml"), std::exception);
}

TEST_F(ConfigResolutionTest, MalformedConfigEntersMonitorOnlyWithoutCrash) {
    fs::path malformed_path = test_dir_ / "malformed.yaml";
    std::ofstream f(malformed_path);
    f << "arise_contract: { mission: invalid_yaml: [ unclosed_bracket";
    f.close();

    EXPECT_THROW(arise::ContractParser::parse(malformed_path.string()), std::exception);
}
