#include "arise/branding/banner.hpp"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <unistd.h>
#include <utility>
#include <vector>

namespace {

std::string trim(const std::string& value) {
    const auto start = value.find_first_not_of(" \t\n\r\"");
    if (start == std::string::npos) return "";
    const auto end = value.find_last_not_of(" \t\n\r\"");
    return value.substr(start, end - start + 1);
}

// Status is a flat JSON object. Render each field supplied by the daemon so
// the CLI stays independent of individual workload metrics and terminology.
std::vector<std::pair<std::string, std::string>> parse_flat_json(const std::string& content) {
    std::vector<std::pair<std::string, std::string>> fields;
    size_t cursor = 0;
    while (true) {
        const auto key_start = content.find('"', cursor);
        if (key_start == std::string::npos) break;
        const auto key_end = content.find('"', key_start + 1);
        if (key_end == std::string::npos) break;
        const auto colon = content.find(':', key_end + 1);
        if (colon == std::string::npos) break;
        const auto value_start = content.find_first_not_of(" \t\n\r", colon + 1);
        if (value_start == std::string::npos) break;
        const bool quoted = content[value_start] == '"';
        const auto value_end = quoted ? content.find('"', value_start + 1)
                                      : content.find_first_of(",}\n\r", value_start);
        if (value_end == std::string::npos) break;
        const auto raw = quoted ? content.substr(value_start + 1, value_end - value_start - 1)
                                : content.substr(value_start, value_end - value_start);
        fields.emplace_back(content.substr(key_start + 1, key_end - key_start - 1), trim(raw));
        cursor = value_end + 1;
    }
    return fields;
}

bool daemon_running() {
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc", ec), end; !ec && it != end; it.increment(ec)) {
        std::ifstream comm(it->path() / "comm");
        std::string name;
        if (std::getline(comm, name) && name == "arised") return true;
    }
    return false;
}

std::string field(const std::vector<std::pair<std::string, std::string>>& fields, const std::string& key) {
    for (const auto& [name, value] : fields) {
        if (name == key) return value == "null" ? "" : value;
    }
    return "";
}

// Branding plus what the daemon last reported. A status file outlives its
// daemon, so nothing from it is shown unless an arised process exists.
int show_banner(const std::string& run_dir) {
    auto rows = arise::branding::build_info();
    const auto hardware = arise::branding::detect_hardware();
    rows.insert(rows.end(), hardware.rows.begin(), hardware.rows.end());
    const std::string status_path = run_dir + "/status.json";
    std::ifstream file(status_path);
    if (!daemon_running()) {
        rows.emplace_back("Runtime", "not running");
    } else if (!file) {
        rows.emplace_back("Runtime", "running, no status at " + status_path);
    } else {
        const auto fields = parse_flat_json(std::string((std::istreambuf_iterator<char>(file)), {}));
        auto state = field(fields, "lifecycle_state");
        if (state.empty() && !field(fields, "total_inferences").empty()) state = "ACTIVE";
        const auto add = [&rows](const char* label, const std::string& value) {
            if (!value.empty()) rows.emplace_back(label, value);
        };
        add("Runtime", state);
        add("Workload", field(fields, "workload_type"));
        add("Model", field(fields, "active_model_id"));
        add("Adaptation", field(fields, "state"));
        add("Health", field(fields, "health_state"));
        if (const auto temp = field(fields, "temp_c"); !temp.empty()) add("CPU temp", temp + " C");
        std::error_code ec;
        const auto written = std::filesystem::last_write_time(status_path, ec);
        if (!ec) {
            const auto age = std::chrono::duration_cast<std::chrono::seconds>(
                std::filesystem::file_time_type::clock::now() - written).count();
            add("Reported", std::to_string(age) + " s ago");
        }
    }
    auto options = arise::branding::terminal_options(STDOUT_FILENO);
    options.accelerator = hardware.accelerator;
    std::cout << arise::branding::render(options, rows);
    return 0;
}

} // namespace

#ifndef ARISE_DEFAULT_RUN_DIR
#define ARISE_DEFAULT_RUN_DIR "/run/arise"
#endif

int main(int argc, char** argv) {
    std::string run_dir = ARISE_DEFAULT_RUN_DIR;
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    } else if (!std::filesystem::exists(run_dir + "/status.json") && std::filesystem::exists("/tmp/arise/status.json")) {
        run_dir = "/tmp/arise";
    }
    if (argc > 1) {
        if (std::string_view(argv[1]) == "--banner") return show_banner(run_dir);
        std::cerr << "usage: arise-status [--banner]\n";
        return 2;
    }
    const std::string status_path = run_dir + "/status.json";
    if (!std::filesystem::exists(status_path)) {
        std::cout << "ARISE daemon is NOT running or status file missing (" << status_path << ")\n";
        return 1;
    }
    std::ifstream file(status_path);
    if (!file.is_open()) {
        std::cerr << "Failed to open status file: " << status_path << "\n";
        return 1;
    }
    const std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    const auto fields = parse_flat_json(content);
    if (fields.empty()) {
        std::cerr << "Status file is not a supported flat JSON object: " << status_path << "\n";
        return 1;
    }
    std::cout << "==================================================\n";
    std::cout << "              ARISE DAEMON STATUS                 \n";
    std::cout << "==================================================\n";
    for (const auto& [key, value] : fields) std::cout << ' ' << key << " : " << value << "\n";
    // Forecasts, only while the sampler is still writing them.
    const std::string prediction_path = run_dir + "/predictive.json";
    std::error_code ec;
    const auto written = std::filesystem::last_write_time(prediction_path, ec);
    if (!ec && std::filesystem::file_time_type::clock::now() - written < std::chrono::seconds(30)) {
        std::ifstream prediction(prediction_path);
        std::cout << "------------------ forecast ----------------------\n" << prediction.rdbuf();
    }
    std::cout << "==================================================\n";
    return 0;
}
