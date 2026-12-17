#pragma once

// Terminal branding. Presentation only: no runtime, sensor or plugin code.

#include <string>
#include <utility>
#include <vector>

namespace arise::branding {

struct BannerOptions {
    bool color{false};
    int columns{80};  // narrower than kFullWidth gives the compact form
};

// Label/value rows. Callers pass only values they actually read.
using Rows = std::vector<std::pair<std::string, std::string>>;

inline constexpr int kFullWidth = 72;

[[nodiscard]] std::string render(const BannerOptions& options, const Rows& rows = {});

// Version, architecture and compiler of this binary.
[[nodiscard]] Rows build_info();

// Colour only on a terminal, and never with NO_COLOR set or TERM=dumb.
[[nodiscard]] BannerOptions terminal_options(int fd);

// Automatic (startup) banner: terminals only, unless ARISE_BANNER=0.
[[nodiscard]] bool startup_banner_enabled(int fd);

} // namespace arise::branding
