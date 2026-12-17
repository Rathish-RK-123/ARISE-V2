#include "arise/branding/banner.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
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
    EXPECT_NE(text.find("solder bench"), std::string::npos);
    EXPECT_NE(text.find("Version"), std::string::npos);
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
