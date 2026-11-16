#include "arise/backend/model_resolver.hpp"
#include "arise/wal/plugin_manager.hpp"
#include "arise/logger.hpp"

#include <gtest/gtest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>

namespace fs = std::filesystem;

class ProductionFoundationTest : public ::testing::Test {
protected:
    void SetUp() override {
        test_dir_ = fs::temp_directory_path() / ("arise_p41_test_" + std::to_string(std::rand()));
        fs::create_directories(test_dir_);
        logger_ = std::make_shared<arise::Logger>(arise::LogLevel::debug);
    }

    void TearDown() override {
        std::error_code ec;
        fs::remove_all(test_dir_, ec);
        unsetenv("ARISE_MODEL_DIR");
        unsetenv("ARISE_PLUGIN_DIR");
        unsetenv("ARISE_CONFIG_FILE");
        unsetenv("ARISE_CONFIG_DIR");
        unsetenv("ARISE_RUN_DIR");
    }

    fs::path test_dir_;
    std::shared_ptr<arise::Logger> logger_;
};

TEST_F(ProductionFoundationTest, ModelResolverRejectsTraversalAndInvalidChars) {
    auto res1 = arise::backend::resolve_model_file("../model.onnx", "");
    EXPECT_FALSE(static_cast<bool>(res1));

    auto res2 = arise::backend::resolve_model_file("model;rm -rf /", "");
    EXPECT_FALSE(static_cast<bool>(res2));
}

TEST_F(ProductionFoundationTest, ModelResolverResolvesDirectExistingFile) {
    fs::path dummy_file = test_dir_ / "test_model.onnx";
    {
        std::ofstream f(dummy_file);
        f << "dummy model data";
    }

    auto res = arise::backend::resolve_model_file("test_model.onnx", dummy_file.string());
    ASSERT_TRUE(static_cast<bool>(res));
    EXPECT_EQ(fs::weakly_canonical(dummy_file).string(), res.value());
}

TEST_F(ProductionFoundationTest, ModelResolverSearchesEnvModelDir) {
    fs::path models_dir = test_dir_ / "env_models";
    fs::create_directories(models_dir);
    fs::path target_model = models_dir / "target_model.onnx";
    {
        std::ofstream f(target_model);
        f << "env model content";
    }

    setenv("ARISE_MODEL_DIR", models_dir.c_str(), 1);

    auto res = arise::backend::resolve_model_file("target_model.onnx", "non_existent_supplied.onnx");
    ASSERT_TRUE(static_cast<bool>(res));
    EXPECT_EQ(fs::weakly_canonical(target_model).string(), res.value());
}

TEST_F(ProductionFoundationTest, ModelResolverReportsSearchedCandidatesOnMissing) {
    auto res = arise::backend::resolve_model_file("missing_model.onnx", "/tmp/does_not_exist_123.onnx");
    ASSERT_FALSE(static_cast<bool>(res));
    std::string err_msg = res.error().what();
    EXPECT_NE(err_msg.find("missing_model.onnx"), std::string::npos);
    EXPECT_NE(err_msg.find("Searched candidates:"), std::string::npos);
}

TEST_F(ProductionFoundationTest, PluginManagerDiscoversEnvPluginDir) {
    fs::path plugin_dir = test_dir_ / "plugins";
    fs::create_directories(plugin_dir);
    setenv("ARISE_PLUGIN_DIR", plugin_dir.c_str(), 1);

    arise::wal::PluginManager pm(logger_);
    pm.discover_plugins(""); // Uses precedence fallback
    // Should search plugin_dir cleanly without throwing
}
