#include "arise/branding/banner.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <string_view>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef ARISE_VERSION_STRING
#define ARISE_VERSION_STRING "unknown"
#endif

namespace arise::branding {
namespace {

constexpr std::string_view kReset = "\x1b[0m";
constexpr std::string_view kWordmark = "\x1b[1;36m";  // bold cyan
constexpr std::string_view kPenguin = "\x1b[1;37m";   // bright white
constexpr std::string_view kBeak = "\x1b[33m";        // yellow
constexpr std::string_view kDim = "\x1b[2m";

// Small supporting processor, beside the wordmark.
constexpr std::array<std::string_view, 7> kChip{
    R"(   | | | |   )",
    R"( .-+-+-+-+-. )",
    R"(-|  .---.  |-)",
    R"(-|  |CPU|  |-)",
    R"(-|  '---'  |-)",
    R"( '-+-+-+-+-' )",
    R"(   | | | |   )"};

constexpr std::array<std::string_view, 7> kName{
    "",
    R"(    _    ____  ___ ____  _____)",
    R"(   / \  |  _ \|_ _/ ___|| ____|)",
    R"(  / _ \ | |_) || |\___ \|  _|)",
    R"( / ___ \|  _ < | | ___) | |___)",
    R"(/_/   \_\_| \_\___|____/|_____|)",
    ""};

// The largest illustration: an original drawing of Tux.
constexpr std::array<std::string_view, 17> kTux{
    R"(           .:########:.)",
    R"(         .##############.)",
    R"(        ###'  '####'  '###)",
    R"(        ##  ()  ##  ()  ##)",
    R"(        ###.  .'  '.  .###)",
    R"(        ###<   \/\/   >###)",
    R"(        ####'.      .'####)",
    R"(       ####    '--'    ####)",
    R"(     .####'            '####.)",
    R"(    .####                ####.)",
    R"(   .####                  ####.)",
    R"(  ####/|                  |\####)",
    R"(  ##'  |                  |  '##)",
    R"(       \                  /)",
    R"(   ____/'.              .'\____)",
    R"(  /       '.__________.'       \)",
    R"(  '-------'            '-------')"};
constexpr std::size_t kBeakLine = 5;
constexpr std::size_t kFeetLine = 14;

// Small supporting soldering station, beside the penguin's feet.
constexpr std::array<std::string_view, 8> kStation{
    R"(     ( ()",
    R"(      \\)",
    R"(       \\__)",
    R"( .------\\>----.)",
    R"( | [====]  ~~  |)",
    R"( |  (o)   (o)  |)",
    R"( '-------------')",
    R"(   solder bench)"};
constexpr std::size_t kStationColumn = 40;

std::string paint(std::string_view text, std::string_view style, bool color) {
    if (!color || text.empty()) return std::string(text);
    return std::string(style) + std::string(text) + std::string(kReset);
}

// Values may come from files, so never pass control characters to a terminal.
std::string printable(std::string_view text) {
    std::string out;
    for (const unsigned char c : text.substr(0, 60)) out.push_back(c >= 0x20 && c < 0x7f ? static_cast<char>(c) : '?');
    return out;
}

} // namespace

std::string render(const BannerOptions& options, const Rows& rows) {
    const bool color = options.color;
    std::string out;
    if (options.columns < kFullWidth) {
        out += paint("ARISE", kWordmark, color) + " - adaptive inference at the edge\n";
    } else {
        for (std::size_t i = 0; i < kChip.size(); ++i) {
            out += "  " + paint(kChip[i], kDim, color) + "    " + paint(kName[i], kWordmark, color) + "\n";
        }
        out += "                     Adaptive Runtime for Inference Service Continuity\n\n";
        const std::size_t offset = kTux.size() - kStation.size();
        for (std::size_t i = 0; i < kTux.size(); ++i) {
            const auto style = (i == kBeakLine || i >= kFeetLine) ? kBeak : kPenguin;
            out += paint(kTux[i], style, color);
            if (i >= offset) {
                out += std::string(kStationColumn - kTux[i].size(), ' ') + paint(kStation[i - offset], kDim, color);
            }
            out += "\n";
        }
        out += paint(std::string(kFullWidth, '-'), kDim, color) + "\n";
    }
    for (const auto& [label, value] : rows) {
        auto name = printable(label);
        name.resize(std::max<std::size_t>(name.size(), 12), ' ');
        out += "  " + paint(name, kDim, color) + " " + printable(value) + "\n";
    }
    return out;
}

Rows build_info() {
#if defined(__aarch64__)
    constexpr const char* arch = "aarch64";
#elif defined(__arm__)
    constexpr const char* arch = "arm";
#elif defined(__x86_64__)
    constexpr const char* arch = "x86_64";
#else
    constexpr const char* arch = "unknown architecture";
#endif
    return {{"Version", std::string(ARISE_VERSION_STRING) + " (" + arch + ", " + __VERSION__ + ")"}};
}

BannerOptions terminal_options(const int fd) {
    BannerOptions options;
    const bool tty = ::isatty(fd) == 1;
    const char* term = std::getenv("TERM");
    const char* no_color = std::getenv("NO_COLOR");
    options.color = tty && (no_color == nullptr || *no_color == '\0') &&
                    (term == nullptr || std::string_view(term) != "dumb");
    winsize size{};
    if (tty && ::ioctl(fd, TIOCGWINSZ, &size) == 0 && size.ws_col > 0) options.columns = size.ws_col;
    return options;
}

bool startup_banner_enabled(const int fd) {
    const char* setting = std::getenv("ARISE_BANNER");
    if (setting != nullptr && std::string_view(setting) == "0") return false;
    return ::isatty(fd) == 1;
}

} // namespace arise::branding
