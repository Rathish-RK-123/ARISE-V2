#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

static std::string extract_json_val(const std::string& content, const std::string& key) {
    auto pos = content.find("\"" + key + "\"");
    if (pos == std::string::npos) return "UNAVAILABLE";
    auto colon = content.find(":", pos);
    if (colon == std::string::npos) return "UNAVAILABLE";
    auto start = content.find_first_not_of(" \t\n\r\"", colon + 1);
    if (start == std::string::npos) return "UNAVAILABLE";
    auto end = content.find_first_of(",}\"\n\r", start);
    if (end == std::string::npos) end = content.length();
    return content.substr(start, end - start);
}

int main(int argc, char** argv) {
    std::string run_dir = "/run/arise";
    if (const char* env = std::getenv("ARISE_RUN_DIR")) {
        run_dir = env;
    } else if (!std::filesystem::exists(run_dir + "/status.json") && std::filesystem::exists("/tmp/arise/status.json")) {
        run_dir = "/tmp/arise";
    }

    std::string status_path = run_dir + "/status.json";
    if (!std::filesystem::exists(status_path)) {
        std::cout << "ARISE daemon is NOT running or status file missing (" << status_path << ")\n";
        return 1;
    }

    std::ifstream f(status_path);
    if (!f.is_open()) {
        std::cerr << "Failed to open status file: " << status_path << "\n";
        return 1;
    }

    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    std::string state     = extract_json_val(content, "state");
    std::string workload  = extract_json_val(content, "workload_type");
    std::string backend   = extract_json_val(content, "backend_name");
    std::string bstate    = extract_json_val(content, "backend_state");
    std::string model     = extract_json_val(content, "active_model_id");
    std::string model_gen = extract_json_val(content, "model_generation");
    std::string temp      = extract_json_val(content, "temp_c");
    std::string power     = extract_json_val(content, "power_w");
    std::string throttled = extract_json_val(content, "throttled");
    std::string recal     = extract_json_val(content, "recalibration_needed");
    std::string inf_count = extract_json_val(content, "inference_count");
    std::string latency   = extract_json_val(content, "latency_ms");
    std::string rtf       = extract_json_val(content, "rtf");

    std::cout << "==================================================\n";
    std::cout << "              ARISE DAEMON STATUS                 \n";
    std::cout << "==================================================\n";
    std::cout << " FSM State           : " << state << "\n";
    std::cout << " Workload Type       : " << workload << "\n";
    std::cout << " Backend Engine      : " << backend << "\n";
    std::cout << " Backend State       : " << bstate << "\n";
    std::cout << " Active Model        : " << model << " (Gen " << model_gen << ")\n";
    std::cout << " CPU Temperature     : " << temp << " C\n";
    std::cout << " Total Power         : " << power << " W\n";
    std::cout << " Throttled           : " << (throttled == "true" ? "YES" : "NO") << "\n";
    std::cout << " Recalibration Req.  : " << (recal == "true" ? "YES" : "NO") << "\n";
    std::cout << " Inferences Processed: " << inf_count << "\n";
    std::cout << " Last Latency        : " << latency << " ms\n";
    std::cout << " Real-Time Factor    : " << rtf << "\n";
    std::cout << " WER Inverse         : UNAVAILABLE\n";
    std::cout << "==================================================\n";

    return 0;
}
