#include "arise/branding/banner.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>

namespace branding = arise::branding;

namespace {
std::size_t widest(const std::string& text) {
    std::istringstream stream(text);
    std::size_t width = 0;
    for (std::string line; std::getline(stream, line);) width = std::max(width, line.size());
    return width;
}

TEST(Banner, PlainOutputHasNoEscapesAndFitsEightyColumns) {
    const auto text = branding::render({false, 80}, branding::build_info());
    EXPECT_EQ(text.find('\x1b'), std::string::npos);
    EXPECT_LE(widest(text), 80U);
    EXPECT_NE(text.find("|CPU|"), std::string::npos);
    EXPECT_NE(text.find(".:########:."), std::string::npos);
    EXPECT_EQ(text.find("solder"), std::string::npos);
    for (const char* label : {"Vision", "LLM", "ASR/TTS", "NLP", "Forecast", "Anomaly", "Robotics", "RL"}) {
        EXPECT_NE(text.find(label), std::string::npos) << label;
    }
    EXPECT_NE(text.find("CPU"), std::string::npos);
    EXPECT_NE(text.find("GPU/accel"), std::string::npos);
    EXPECT_NE(text.find("MEMORY"), std::string::npos);
    EXPECT_EQ(text.find("CUDA"), std::string::npos);
    EXPECT_NE(text.find("Version"), std::string::npos);
}

TEST(Banner, AcceleratorBoxReflectsWhatWasDetected) {
    using branding::AcceleratorState;
    const auto draw = [](AcceleratorState state) {
        branding::BannerOptions options{false, 80, state};
        return branding::render(options);
    };
    EXPECT_NE(draw(AcceleratorState::none).find("not found"), std::string::npos);
    EXPECT_NE(draw(AcceleratorState::detected).find("detected"), std::string::npos);
    EXPECT_EQ(draw(AcceleratorState::none).find("detected"), std::string::npos);
    EXPECT_LE(widest(draw(AcceleratorState::detected)), 80U);
}

TEST(Banner, HardwareProbeReportsOnlyWhatExists) {
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("arise_hw_" + std::to_string(::getpid()));
    fs::create_directories(root / "proc");
    fs::create_directories(root / "dev");
    std::ofstream(root / "proc/meminfo") << "MemTotal:        8000000 kB\n";
    const auto none = branding::detect_hardware(root.string());
    EXPECT_EQ(none.accelerator, branding::AcceleratorState::none);
    bool saw_none_row = false;
    for (const auto& [label, value] : none.rows) {
        if (label == "Accelerator") saw_none_row = value.find("none detected") != std::string::npos;
    }
    EXPECT_TRUE(saw_none_row);

    std::ofstream(root / "dev/hailo0") << "";
    const auto some = branding::detect_hardware(root.string());
    EXPECT_EQ(some.accelerator, branding::AcceleratorState::detected);
    bool names_device = false;
    for (const auto& [label, value] : some.rows) {
        if (label == "Accelerator") names_device = value.find("hailo0") != std::string::npos;
    }
    EXPECT_TRUE(names_device);
    fs::remove_all(root);
}

TEST(Banner, ColourIsOptional) {
    EXPECT_NE(branding::render({true, 80}).find("\x1b[1;36m"), std::string::npos);
}

TEST(Banner, NarrowTerminalGetsCompactForm) {
    const auto text = branding::render({false, 50}, {{"State", "ARMED"}});
    EXPECT_EQ(text.find("|CPU|"), std::string::npos);
    EXPECT_NE(text.find("ARMED"), std::string::npos);
    EXPECT_LE(widest(text), 50U);
}

TEST(Banner, ShowsNoStatusUnlessGiven) {
    const auto text = branding::render({false, 80});
    EXPECT_EQ(text.find("State"), std::string::npos);
    EXPECT_EQ(text.find("Temp"), std::string::npos);
}

TEST(Banner, ValuesCannotInjectTerminalControlSequences) {
    const auto text = branding::render({false, 80}, {{"Workload", "x\x1b]0;owned\x07y"}});
    EXPECT_EQ(text.find('\x1b'), std::string::npos);
    EXPECT_EQ(text.find('\x07'), std::string::npos);
}

TEST(Banner, StartupBannerStaysOutOfPipesAndCanBeDisabled) {
    int fds[2];
    ASSERT_EQ(::pipe(fds), 0);
    ::unsetenv("ARISE_BANNER");
    EXPECT_FALSE(branding::startup_banner_enabled(fds[1]));
    ::setenv("ARISE_BANNER", "0", 1);
    EXPECT_FALSE(branding::startup_banner_enabled(STDOUT_FILENO));
    ::unsetenv("ARISE_BANNER");
    EXPECT_FALSE(branding::terminal_options(fds[1]).color);
    ::close(fds[0]);
    ::close(fds[1]);
}
} // namespace
