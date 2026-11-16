#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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
    std::cout << "==================================================\n";
    return 0;
}
