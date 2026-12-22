#include "arise/branding/banner.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>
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

// Right-hand panel: the workloads ARISE manages, and the compute it schedules
// them onto. {ACCEL} is replaced by what was actually detected.
constexpr std::array<std::string_view, 17> kPanel{
    R"(  workloads managed by ARISE)",
    R"( (o) Vision       [>_] LLM)",
    R"( ((o)) ASR/TTS    Aa NLP)",
    R"( /\/\ Forecast    _/\_ Anomaly)",
    R"( <o_o> Robotics   @-> RL)",
    R"(    \       |       |       /)",
    R"(     v      v       v      v)",
    R"( .----------.       .-------------.)",
    R"( |   CPU    |<=====>| GPU/accel   |)",
    R"( | scheduler|       | {ACCEL} |)",
    R"( '-----+----'       '------+------')",
    R"(       |                   |)",
    R"(       '---------+---------')",
    R"(                 v)",
    R"(          .---------------.)",
    R"(          |  MEMORY (RAM)  |)",
    R"(          '---------------')"};
constexpr std::size_t kPanelColumn = 37;

std::string_view accelerator_label(const AcceleratorState state) {
    switch (state) {
        case AcceleratorState::detected: return "detected   ";
        case AcceleratorState::none: return "not found  ";
        case AcceleratorState::unknown: break;
    }
    return "optional   ";
}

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
        for (std::size_t i = 0; i < kTux.size(); ++i) {
            const auto style = (i == kBeakLine || i >= kFeetLine) ? kBeak : kPenguin;
            out += paint(kTux[i], style, color);
            std::string panel(kPanel[i]);
            if (const auto at = panel.find("{ACCEL}"); at != std::string::npos) {
                panel.replace(at, 7, accelerator_label(options.accelerator));
            }
            out += std::string(kPanelColumn - kTux[i].size(), ' ') + paint(panel, kDim, color);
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

Hardware detect_hardware(const std::string& root) {
    namespace fs = std::filesystem;
    Hardware hw;
    const auto read_line = [&root](const std::string& path) {
        std::ifstream file(root + path);
        std::string line;
        std::getline(file, line);
        line.erase(std::remove(line.begin(), line.end(), '\0'), line.end());
        return line;
    };
    if (auto model = read_line("/proc/device-tree/model"); !model.empty()) hw.rows.emplace_back("Board", model);

    std::string cpu = std::to_string(std::max(1U, std::thread::hardware_concurrency())) + " cores";
    {
        std::ifstream info(root + "/proc/cpuinfo");
        for (std::string line; std::getline(info, line);) {
            if (line.rfind("Model name", 0) == 0 || line.rfind("model name", 0) == 0) {
                if (const auto colon = line.find(':'); colon != std::string::npos && colon + 2 <= line.size()) {
                    cpu += ", " + line.substr(colon + 2);
                }
                break;
            }
        }
    }
    hw.rows.emplace_back("CPU", cpu);

    std::ifstream mem(root + "/proc/meminfo");
    for (std::string key, unit; mem >> key;) {
        unsigned long long kb = 0;
        mem >> kb >> unit;
        if (key == "MemTotal:") {
            hw.rows.emplace_back("Memory", std::to_string((kb + 512 * 1024) / (1024 * 1024)) + " GB RAM");
            break;
        }
    }

    // Device nodes that indicate a GPU or inference accelerator.
    std::vector<std::string> found;
    std::error_code ec;
    const auto drm = fs::path(root + "/sys/class/drm");
    if (fs::is_directory(drm, ec)) {
        for (const auto& entry : fs::directory_iterator(drm, ec)) {
            const auto name = entry.path().filename().string();
            if (name.rfind("card", 0) != 0 || name.find('-') != std::string::npos) continue;
            std::error_code link_ec;
            const auto driver = fs::read_symlink(entry.path() / "device/driver", link_ec);
            found.push_back("DRM " + (link_ec ? name : driver.filename().string()));
        }
    }
    for (const char* node : {"/dev/nvidia0", "/dev/kfd", "/dev/hailo0", "/dev/apex_0", "/dev/accel/accel0"}) {
        if (fs::exists(root + node, ec)) found.emplace_back(fs::path(node).filename().string());
    }
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    if (found.empty()) {
        hw.accelerator = AcceleratorState::none;
        hw.rows.emplace_back("Accelerator", "none detected; inference runs on the CPU");
    } else {
        hw.accelerator = AcceleratorState::detected;
        std::string list;
        for (const auto& item : found) list += (list.empty() ? "" : ", ") + item;
        hw.rows.emplace_back("Accelerator", list + " (present; ARISE backends use the CPU)");
    }
    return hw;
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
