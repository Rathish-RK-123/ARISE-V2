// The llama.cpp language-model plugin, loaded the way the daemon loads it:
// in-process and in a worker process. Needs a GGUF model; set
// ARISE_LLM_TEST_MODEL to run it (any model works, a tiny one is fastest).
// Results are x86 only; nothing here is a Raspberry Pi measurement.
#include <gtest/gtest.h>

#include "arise/contract.hpp"
#include "arise/wal/plugin_manager.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace arise;
using namespace arise::wal;

namespace {

std::string model_path() {
    const char* path = std::getenv("ARISE_LLM_TEST_MODEL");
    return path != nullptr ? path : "";
}

long rss_kb() {
    std::ifstream status("/proc/self/status");
    std::string key;
    long value = 0;
    while (status >> key) {
        if (key == "VmRSS:") { status >> value; return value; }
        status.ignore(1 << 10, '\n');
    }
    return 0;
}

class LlmPlugin : public ::testing::TestWithParam<bool> {  // param: isolated
protected:
    void SetUp() override {
        if (model_path().empty() || !fs::exists(model_path())) GTEST_SKIP() << "ARISE_LLM_TEST_MODEL is not set";
        logger = std::make_shared<Logger>(LogLevel::warning);
        manager = std::make_unique<PluginManager>(logger);
        manager->set_trust_file(fs::path{});  // plugin dir below has no list; verified separately
        dir = fs::temp_directory_path() / ("arise-llm-test-" + std::to_string(::getpid()) + (GetParam() ? "-iso" : "-in"));
        fs::remove_all(dir);
        fs::create_directories(dir);
        fs::copy_file(ARISE_LLM_PLUGIN_PATH, dir / "arise_plugin_llm.so");
        if (GetParam()) {
            IsolationOptions options;
            options.host_path = ARISE_PLUGIN_HOST_PATH;
            options.inference_timeout = std::chrono::seconds(120);
            manager->isolate(options);
        }
        manager->discover_plugins(dir.string());
        plugin = manager->activate_plugin("LanguageModel");
        ASSERT_NE(plugin, nullptr);
        ASSERT_TRUE(plugin->configure(""));
    }
    void TearDown() override {
        plugin.reset();
        manager.reset();
        std::error_code ec;
        fs::remove_all(dir, ec);
    }

    // Loads the model and runs one completion; returns the generated text.
    std::optional<std::string> complete(std::shared_ptr<backend::IBackendEngine>& engine,
                                        std::unique_ptr<backend::IModelHandle>& handle) {
        auto provider = plugin->workload_input_provider();
        if (!provider) return std::nullopt;
        ModelSpec spec{"llm", model_path(), "LlamaCpp", 0.5, {1}};
        auto inputs = (*provider)(spec);
        if (!inputs) return std::nullopt;
        backend::InferenceRequest request;
        request.model_handle = handle.get();
        request.model_id = handle->get_id();
        request.inputs = std::move(inputs.value());
        auto submitted = engine->submit(std::move(request));
        if (!submitted) return std::nullopt;
        auto result = engine->wait(submitted.value(), std::chrono::seconds(120));
        if (!result || result.value().error || result.value().outputs.empty()) return std::nullopt;
        const auto& out = result.value().outputs[0];
        return std::string(reinterpret_cast<const char*>(out.data.data()), out.data.size());
    }

    std::shared_ptr<Logger> logger;
    std::unique_ptr<PluginManager> manager;
    std::shared_ptr<PluginWrapper> plugin;
    fs::path dir;
};

TEST_P(LlmPlugin, ManifestDescribesALanguageModelPlugin) {
    const auto infos = manager->list_plugins();
    ASSERT_EQ(infos.size(), 1U);
    EXPECT_STREQ(infos[0]->supported_workload_type, "LanguageModel");
    EXPECT_EQ(plugin->plugin_name(), "llama.cpp Language Model Plugin");
}

TEST_P(LlmPlugin, GeneratesTextAndFreesTheModel) {
    ASSERT_TRUE(plugin->initialize());
    ASSERT_TRUE(plugin->acquire());
    ASSERT_TRUE(plugin->start());
    auto engine = plugin->create_backend("LlamaCpp");
    ASSERT_NE(engine, nullptr);
    auto loaded = engine->load_model("llm", model_path());
    ASSERT_TRUE(loaded) << "model failed to load";
    auto handle = std::move(loaded.value());
    const auto text = complete(engine, handle);
    ASSERT_TRUE(text.has_value());
    EXPECT_FALSE(text->empty());
    EXPECT_EQ(plugin->health_check(), std::optional<bool>(true));
    handle.reset();
    engine.reset();
    EXPECT_TRUE(plugin->stop());
    EXPECT_TRUE(plugin->release());
    EXPECT_TRUE(plugin->shutdown());
}

TEST_P(LlmPlugin, MissingOrCorruptModelFailsWithoutCrashing) {
    ASSERT_TRUE(plugin->initialize());
    ASSERT_TRUE(plugin->acquire());
    auto engine = plugin->create_backend("LlamaCpp");
    ASSERT_NE(engine, nullptr);
    EXPECT_FALSE(engine->load_model("llm", (dir / "does-not-exist.gguf").string()));
    std::ofstream(dir / "corrupt.gguf") << "GGUF but not really a model";
    EXPECT_FALSE(engine->load_model("llm", (dir / "corrupt.gguf").string()));
    // The plugin is still usable afterwards.
    {
        auto loaded = engine->load_model("llm", model_path());
        EXPECT_TRUE(loaded);
    }
    engine.reset();
    EXPECT_TRUE(plugin->release());
}

TEST_P(LlmPlugin, RepeatedLoadAndReleaseDoesNotGrowMemory) {
    constexpr int kRounds = 8;
    long after_warmup = 0;
    for (int round = 0; round < kRounds; ++round) {
        ASSERT_TRUE(plugin->initialize());
        ASSERT_TRUE(plugin->acquire());
        ASSERT_TRUE(plugin->start());
        auto engine = plugin->create_backend("LlamaCpp");
        ASSERT_NE(engine, nullptr);
        auto loaded = engine->load_model("llm", model_path());
        ASSERT_TRUE(loaded);
        auto handle = std::move(loaded.value());
        ASSERT_TRUE(complete(engine, handle).has_value());
        handle.reset();
        engine.reset();
        ASSERT_TRUE(plugin->stop());
        ASSERT_TRUE(plugin->release());
        if (round == 1) after_warmup = rss_kb();
    }
    // In a worker the plugin's memory is not ours at all; in-process, the
    // allocator may keep some, so the bound is generous but finite.
    const long growth = rss_kb() - after_warmup;
    if (GetParam()) EXPECT_LT(growth, 4096) << "isolated: the daemon must not grow";
    else EXPECT_LT(growth, 64 * 1024) << "in-process growth " << growth << " kB";
}

INSTANTIATE_TEST_SUITE_P(Modes, LlmPlugin, ::testing::Bool(),
                         [](const auto& info) { return info.param ? "Isolated" : "InProcess"; });

TEST(LlmPluginBuild, PluginAndLibrariesAreRelocatable) {
    // Everything the plugin needs must be found without the llama.cpp build tree.
    std::ostringstream command;
    command << "ldd " << ARISE_LLM_PLUGIN_PATH << " 2>&1";
    FILE* pipe = ::popen(command.str().c_str(), "r");
    ASSERT_NE(pipe, nullptr);
    std::string output;
    char buffer[512];
    while (std::fgets(buffer, sizeof buffer, pipe) != nullptr) output += buffer;
    ::pclose(pipe);
    EXPECT_EQ(output.find("not found"), std::string::npos) << output;
}

}  // namespace
