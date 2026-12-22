#pragma once

// Terminal branding. Presentation only: no runtime, sensor or plugin code.

#include <string>
#include <utility>
#include <vector>

namespace arise::branding {

// What the hardware probe found. `unknown` (probe not run) is drawn as an
// optional accelerator; ARISE never draws one it did not detect as present.
enum class AcceleratorState { unknown, none, detected };

struct BannerOptions {
    bool color{false};
    int columns{80};  // narrower than kFullWidth gives the compact form
    AcceleratorState accelerator{AcceleratorState::unknown};
};

// Label/value rows. Callers pass only values they actually read.
using Rows = std::vector<std::pair<std::string, std::string>>;

inline constexpr int kFullWidth = 72;

[[nodiscard]] std::string render(const BannerOptions& options, const Rows& rows = {});

// Version, architecture and compiler of this binary.
[[nodiscard]] Rows build_info();

struct Hardware {
    Rows rows;
    AcceleratorState accelerator{AcceleratorState::none};
};

// Reads only /proc, /sys and /dev (under `root`, for tests): model, CPU count,
// RAM, and GPU/accelerator device nodes. A device node means hardware is
// present, not that any ARISE plugin uses it; the inference backends shipped
// here run on the CPU, and the row says so.
[[nodiscard]] Hardware detect_hardware(const std::string& root = "");

// Colour only on a terminal, and never with NO_COLOR set or TERM=dumb.
[[nodiscard]] BannerOptions terminal_options(int fd);

// Automatic (startup) banner: terminals only, unless ARISE_BANNER=0.
[[nodiscard]] bool startup_banner_enabled(int fd);

} // namespace arise::branding
