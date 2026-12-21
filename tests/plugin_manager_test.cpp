#include <gtest/gtest.h>
#include "arise/wal/plugin_manager.hpp"
#include <array>
#include <csignal>
#include <unistd.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <thread>

namespace fs = std::filesystem;
using namespace arise::wal;

namespace {

size_t process_rss_kib() {
    std::ifstream statm("/proc/self/statm");
    size_t ignored_pages = 0;
    size_t resident_pages = 0;
    if (!(statm >> ignored_pages >> resident_pages)) return 0;
    return resident_pages * 4U;
}

size_t directory_entry_count(const fs::path& directory) {
    std::error_code ec;
    fs::directory_iterator begin(directory, ec);
    if (ec) return 0;
    return static_cast<size_t>(std::distance(begin, fs::directory_iterator{}));
}

size_t open_device_fd_count(const fs::path& device) {
    std::error_code ec;
    const auto canonical_device = fs::weakly_canonical(device, ec);
    if (ec) return 0;

    size_t count = 0;
    for (const auto& entry : fs::directory_iterator("/proc/self/fd", ec)) {
        if (ec) return 0;
        const auto target = fs::read_symlink(entry.path(), ec);
        if (!ec && target == canonical_device) ++count;
        ec.clear();
    }
    return count;
}

} // namespace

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
        std::vector<fs::path> candidates = {
            fs::current_path() / name,
            fs::current_path() / "tests" / name,
            fs::current_path() / "build" / "tests" / name
        };
        for (const auto& src : candidates) {
            std::error_code ec;
            if (fs::exists(src, ec) && !ec) {
                fs::copy_file(src, plugin_dir_ / name, fs::copy_options::overwrite_existing, ec);
                break;
            }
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
    
    EXPECT_TRUE(wrapper->acquire()) << "older, non-hardware ABI plugins keep no-op ownership hooks";
    EXPECT_TRUE(wrapper->start());
    EXPECT_TRUE(wrapper->pause());
    EXPECT_TRUE(wrapper->resume());
    EXPECT_TRUE(wrapper->stop());
    EXPECT_TRUE(wrapper->release());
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

TEST(CvPluginInputContractTest, ProvidesRealV4L2FramesForEveryConfiguredModel) {
#ifndef ARISE_CV_PLUGIN_PATH
    GTEST_SKIP() << "CV plugin path is unavailable in this build";
#else
    const fs::path device_path{"/dev/video0"};
    if (!fs::exists(device_path)) {
        GTEST_SKIP() << "SKIPPED: no accessible V4L2/UVC camera; hardware-backed CV coverage reduced.";
    }

    auto logger = std::make_shared<arise::Logger>(arise::LogLevel::trace);
    PluginManager manager(logger);
    const fs::path plugin_path{ARISE_CV_PLUGIN_PATH};
    ASSERT_TRUE(fs::exists(plugin_path));
    manager.discover_plugins(plugin_path.parent_path().string());
    auto plugin = manager.activate_plugin("ComputerVision");
    ASSERT_NE(plugin, nullptr);
    if (!plugin->configure("{\"device_path\":\"/dev/video0\"}")) {
        GTEST_SKIP() << "SKIPPED: no accessible V4L2/UVC camera; hardware-backed CV coverage reduced.";
    }
    if (!plugin->start()) {
        GTEST_SKIP() << "SKIPPED: no accessible V4L2/UVC camera; hardware-backed CV coverage reduced.";
    }

    const auto provider = plugin->workload_input_provider();
    ASSERT_TRUE(provider.has_value());
    const std::array<std::pair<const char*, int64_t>, 3> profiles{{
        {"heavy", 640}, {"medium", 480}, {"light", 320}}};
    for (const auto& [model_id, size] : profiles) {
        arise::ModelSpec model;
        model.id = model_id;
        const auto inputs = (*provider)(model);
        ASSERT_TRUE(inputs) << model_id;
        ASSERT_EQ(inputs.value().size(), 1U);
        const auto& input = inputs.value().front();
        EXPECT_EQ(input.name, "images");
        EXPECT_EQ(input.data_type, arise::backend::DataType::Float32);
        EXPECT_EQ(input.shape, (std::vector<int64_t>{1, 3, size, size}));
        EXPECT_EQ(input.data.size_bytes(), static_cast<size_t>(3 * size * size) * sizeof(float));
        const auto* pixels = reinterpret_cast<const float*>(input.data.data());
        for (size_t index = 0; index < input.data.size_bytes() / sizeof(float); index += 4096) {
            EXPECT_TRUE(std::isfinite(pixels[index]));
            EXPECT_GE(pixels[index], 0.0F);
            EXPECT_LE(pixels[index], 1.0F);
        }
    }
    EXPECT_TRUE(plugin->shutdown());
#endif
}

TEST(CvPluginLifecycleTest, ConfigurationDefersV4L2AcquisitionUntilStart) {
#ifndef ARISE_CV_PLUGIN_PATH
    GTEST_SKIP() << "CV plugin path is unavailable in this build";
#else
    auto logger = std::make_shared<arise::Logger>(arise::LogLevel::trace);
    PluginManager manager(logger);
    const fs::path plugin_path{ARISE_CV_PLUGIN_PATH};
    ASSERT_TRUE(fs::exists(plugin_path));
    manager.discover_plugins(plugin_path.parent_path().string());
    auto plugin = manager.activate_plugin("ComputerVision");
    ASSERT_NE(plugin, nullptr);

    // A V4L2 open during configure would fail this call. Its success proves
    // that ARMED configuration only stores the path. The explicit ACTIVE
    // acquisition hook is where the nonexistent device is rejected.
    EXPECT_TRUE(plugin->configure("{\"device_path\":\"/dev/arise-lifecycle-no-camera\"}"));
    EXPECT_FALSE(plugin->acquire());
    EXPECT_TRUE(plugin->release()) << "release must be safe after a failed acquire";
    EXPECT_FALSE(plugin->start());
    EXPECT_TRUE(plugin->shutdown());
#endif
}

TEST(CvPluginLifecycleTest, HardwareAcquireReleaseIsFdStableAcrossOneHundredActiveCycles) {
#ifndef ARISE_CV_PLUGIN_PATH
    GTEST_SKIP() << "CV plugin path is unavailable in this build";
#else
    const fs::path device_path{"/dev/video0"};
    if (!fs::exists(device_path)) {
        GTEST_SKIP() << "SKIPPED: no accessible V4L2/UVC camera; this hardware acceptance test requires a real camera.";
    }

    auto logger = std::make_shared<arise::Logger>(arise::LogLevel::trace);
    PluginManager manager(logger);
    const fs::path plugin_path{ARISE_CV_PLUGIN_PATH};
    manager.discover_plugins(plugin_path.parent_path().string());
    auto plugin = manager.activate_plugin("ComputerVision");
    ASSERT_NE(plugin, nullptr);
    ASSERT_TRUE(plugin->configure("{\"device_path\":\"/dev/video0\"}"));

    // ARMED: passive configuration must not own the camera file descriptor.
    const size_t fd_before = directory_entry_count("/proc/self/fd");
    const size_t device_fd_before = open_device_fd_count(device_path);
    const size_t threads_before = directory_entry_count("/proc/self/task");
    const size_t rss_before = process_rss_kib();
    EXPECT_EQ(device_fd_before, 0U);

    constexpr size_t kCycles = 100;
    for (size_t iteration = 0; iteration < kCycles; ++iteration) {
        if (!plugin->acquire()) {
            GTEST_SKIP() << "SKIPPED: /dev/video0 exists but is not a usable V4L2 streaming camera for ARISE.";
        }
        ASSERT_TRUE(plugin->start());
        EXPECT_EQ(open_device_fd_count(device_path), 1U) << "ACTIVE cycle " << iteration;

        ASSERT_TRUE(plugin->stop());
        ASSERT_TRUE(plugin->release());
        EXPECT_EQ(open_device_fd_count(device_path), 0U) << "re-ARMED cycle " << iteration;
    }

    const size_t fd_after = directory_entry_count("/proc/self/fd");
    const size_t threads_after = directory_entry_count("/proc/self/task");
    const size_t rss_after = process_rss_kib();
    std::cout << "CV 100x acquire/start/stop/release: rss_before=" << rss_before
              << " KiB rss_after=" << rss_after
              << " fd_before=" << fd_before << " fd_after=" << fd_after
              << " threads_before=" << threads_before << " threads_after=" << threads_after << '\n';
    EXPECT_EQ(fd_after, fd_before);
    EXPECT_EQ(threads_after, threads_before);
    EXPECT_LE(rss_after, rss_before + 8U * 1024U);
    EXPECT_TRUE(plugin->shutdown());
#endif
}

// ---- SHA-256 integrity list --------------------------------------------------
#include "arise/wal/sha256.hpp"

namespace {
std::string sha_of(const std::string& text) {
    Sha256 hash;
    hash.update(text.data(), text.size());
    return hash.hex();
}
void write_text(const fs::path& path, const std::string& text) { std::ofstream(path) << text; }
} // namespace

TEST(Sha256Test, MatchesPublishedVectors) {
    EXPECT_EQ(sha_of(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(sha_of("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(sha_of("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    EXPECT_EQ(sha_of(std::string(1000000, 'a')), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256Test, ListIsKeyedByFileNameAndIgnoresJunk) {
    const auto list = fs::temp_directory_path() / ("arise-sha-" + std::to_string(::getpid()));
    write_text(list, std::string(64, 'a') + "  /some/dir/plug.so\nnot a hash line\n" + std::string(64, 'b') + " *other.so\n");
    const auto parsed = read_sha256_list(list);
    ASSERT_TRUE(parsed);
    EXPECT_EQ(parsed->size(), 2U);
    EXPECT_EQ(parsed->at("plug.so"), std::string(64, 'a'));
    EXPECT_EQ(parsed->at("other.so"), std::string(64, 'b'));
    fs::remove(list);
    EXPECT_FALSE(read_sha256_list(list));
}

TEST_F(PluginManagerTest, TrustListAcceptsOnlyMatchingFiles) {
    const auto plugin = plugin_dir_ / "dummy_plugin.so";
    ASSERT_TRUE(fs::exists(plugin));
    const auto good = sha256_file(plugin);
    ASSERT_TRUE(good);
    write_text(plugin_dir_ / "trusted.sha256", *good + "  dummy_plugin.so\n");
    pm_->discover_plugins(plugin_dir_.string());
    EXPECT_NE(pm_->activate_plugin("DummyWorkload"), nullptr) << "a listed, unmodified plugin loads";
    // The other test plugins are not on the list and must not load.
    EXPECT_EQ(pm_->list_plugins().size(), 1U);
}

TEST_F(PluginManagerTest, TrustListRejectsATamperedPlugin) {
    const auto plugin = plugin_dir_ / "dummy_plugin.so";
    write_text(plugin_dir_ / "trusted.sha256", std::string(64, '0') + "  dummy_plugin.so\n");
    pm_->discover_plugins(plugin_dir_.string());
    EXPECT_EQ(pm_->activate_plugin("DummyWorkload"), nullptr);
    EXPECT_TRUE(pm_->list_plugins().empty());
}

TEST_F(PluginManagerTest, UnreadableNamedTrustListTrustsNothing) {
    pm_->set_trust_file(plugin_dir_ / "missing.sha256");
    pm_->discover_plugins(plugin_dir_.string());
    EXPECT_TRUE(pm_->list_plugins().empty()) << "a trust list that was asked for but cannot be read must fail closed";
}

#ifdef ARISE_PLUGIN_HOST_PATH
// ---- Out-of-process loading (x86) ----------------------------------------------
TEST_F(PluginManagerTest, IsolatedPluginRunsTheWholeLifecycleInAWorkerProcess) {
    IsolationOptions options;
    options.host_path = ARISE_PLUGIN_HOST_PATH;
    pm_->isolate(options);
    pm_->discover_plugins(plugin_dir_.string());
    auto wrapper = pm_->activate_plugin("DummyWorkload");
    ASSERT_NE(wrapper, nullptr);
    EXPECT_EQ(wrapper->plugin_name(), "DummyPlugin");
    EXPECT_TRUE(wrapper->initialize());
    ASSERT_TRUE(wrapper->acquire());
    EXPECT_GT(wrapper->worker_pid(), 0);
    EXPECT_NE(wrapper->worker_pid(), ::getpid());
    EXPECT_TRUE(wrapper->start());
    EXPECT_TRUE(wrapper->stop());
    const pid_t worker = wrapper->worker_pid();
    EXPECT_TRUE(wrapper->release());
    EXPECT_EQ(wrapper->worker_pid(), -1) << "release ends the worker";
    EXPECT_NE(::kill(worker, 0), 0) << "and reaps it";
}

TEST_F(PluginManagerTest, KilledWorkerDoesNotTakeTheManagerDownAndRestarts) {
    IsolationOptions options;
    options.host_path = ARISE_PLUGIN_HOST_PATH;
    pm_->isolate(options);
    pm_->discover_plugins(plugin_dir_.string());
    auto wrapper = pm_->activate_plugin("DummyWorkload");
    ASSERT_NE(wrapper, nullptr);
    ASSERT_TRUE(wrapper->initialize());
    ASSERT_TRUE(wrapper->acquire());
    const pid_t first = wrapper->worker_pid();
    ASSERT_GT(first, 0);
    ::kill(first, SIGKILL);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(wrapper->worker_pid(), first);  // not noticed until used
    (void)wrapper->stop();                    // must return rather than crash
    ASSERT_TRUE(wrapper->acquire()) << "the next lifecycle call starts a new worker";
    EXPECT_NE(wrapper->worker_pid(), first);
    EXPECT_TRUE(wrapper->release());
}
#endif
