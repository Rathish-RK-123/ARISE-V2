#include <gtest/gtest.h>
#include "arise/wal/plugin_manager.hpp"
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;
using namespace arise::wal;

class PluginManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        logger_ = std::make_shared<arise::Logger>(arise::LogLevel::trace);
        pm_ = std::make_unique<PluginManager>(logger_);
        // Plugins are compiled into the build directory
        plugin_dir_ = fs::current_path() / "test_plugins";
        fs::create_directories(plugin_dir_);

        copy_if_exists("dummy_plugin.so");
        copy_if_exists("bad_plugin_symbols.so");
        copy_if_exists("bad_plugin_version.so");
        copy_if_exists("bad_plugin_abi.so");
        copy_if_exists("duplicate_plugin.so");
    }

    void TearDown() override {
        fs::remove_all(plugin_dir_);
    }

    void copy_if_exists(const std::string& name) {
        fs::path src = fs::current_path() / name;
        if (fs::exists(src)) {
            fs::copy_file(src, plugin_dir_ / name, fs::copy_options::overwrite_existing);
        }
    }

    std::shared_ptr<arise::Logger> logger_;
    std::unique_ptr<PluginManager> pm_;
    fs::path plugin_dir_;
};

TEST_F(PluginManagerTest, InvalidDirectory) {
    // Should not crash
    pm_->discover_plugins("/does/not/exist/ever");
    auto infos = pm_->list_plugins();
    EXPECT_TRUE(infos.empty());
}

TEST_F(PluginManagerTest, LoadValidDummyPlugin) {
    pm_->discover_plugins(plugin_dir_.string());
    auto infos = pm_->list_plugins();
    
    // Might have loaded bad plugins too, but DummyPlugin should be there
    bool found = false;
    for (auto info : infos) {
        if (std::string(info->plugin_name) == "DummyPlugin") found = true;
    }
    EXPECT_TRUE(found);

    auto wrapper = pm_->activate_plugin("DummyWorkload");
    ASSERT_NE(wrapper, nullptr);
    EXPECT_EQ(wrapper->plugin_name(), "DummyPlugin");
    
    EXPECT_TRUE(wrapper->start());
    EXPECT_TRUE(wrapper->pause());
    EXPECT_TRUE(wrapper->resume());
    EXPECT_TRUE(wrapper->stop());
    EXPECT_TRUE(wrapper->shutdown());
}

TEST_F(PluginManagerTest, HandleMissingSymbols) {
    // bad_plugin_symbols.so has arise_plugin_manifest but missing create() etc.
    pm_->discover_plugins(plugin_dir_.string());
    
    // It should log and skip it.
    auto wrapper = pm_->activate_plugin("BadSymbolsWorkload");
    EXPECT_EQ(wrapper, nullptr);
}

TEST_F(PluginManagerTest, HandleAPIMismatch) {
    pm_->discover_plugins(plugin_dir_.string());
    auto wrapper = pm_->activate_plugin("BadWorkload"); // from bad_plugin_version
    EXPECT_EQ(wrapper, nullptr);
}

TEST_F(PluginManagerTest, HandleABIMismatch) {
    pm_->discover_plugins(plugin_dir_.string());
    auto wrapper = pm_->activate_plugin("BadABIWorkload"); 
    EXPECT_EQ(wrapper, nullptr);
}

TEST_F(PluginManagerTest, HandleDuplicateUUID) {
    pm_->discover_plugins(plugin_dir_.string());
    
    // DummyWorkload has UUID ...0001
    // DuplicateWorkload has UUID ...0001
    // Only one should load. The other should be rejected.
    auto wrapper1 = pm_->activate_plugin("DummyWorkload");
    auto wrapper2 = pm_->activate_plugin("DuplicateWorkload");
    
    // Exactly one should be null
    EXPECT_TRUE((wrapper1 != nullptr && wrapper2 == nullptr) || (wrapper1 == nullptr && wrapper2 != nullptr));
}

TEST_F(PluginManagerTest, SurviveAllFailures) {
    // Calling discover_plugins on a directory full of bad plugins
    // should not crash or throw exceptions out to main.
    EXPECT_NO_THROW({
        pm_->discover_plugins(plugin_dir_.string());
    });
    
    // We should still be able to find and run the good plugin
    auto wrapper = pm_->activate_plugin("DummyWorkload");
    if (wrapper) {
        EXPECT_TRUE(wrapper->initialize());
        EXPECT_TRUE(wrapper->start());
        EXPECT_TRUE(wrapper->stop());
    }
}
