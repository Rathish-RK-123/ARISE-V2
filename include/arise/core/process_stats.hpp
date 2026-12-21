#pragma once
// Reads another process's (or our own) usage from procfs.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <unistd.h>

namespace arise {

// utime + stime of all threads, in clock ticks. `process` is a pid or "self".
inline std::optional<std::uint64_t> process_cpu_ticks(const std::filesystem::path& root, const std::string& process) {
    std::ifstream in(root / "proc" / process / "stat");
    std::string line;
    if (!std::getline(in, line)) return std::nullopt;
    const auto name_end = line.rfind(')');  // the command name may hold spaces
    if (name_end == std::string::npos) return std::nullopt;
    std::istringstream fields(line.substr(name_end + 1));
    std::string skipped;
    for (int i = 0; i < 11; ++i) fields >> skipped;  // state .. cmajflt
    std::uint64_t user = 0, system = 0;
    if (!(fields >> user >> system)) return std::nullopt;
    return user + system;
}

inline std::optional<double> process_rss_mb(const std::string& process) {
    std::ifstream statm("/proc/" + process + "/statm");
    long size = 0, resident = 0;
    if (!(statm >> size >> resident)) return std::nullopt;
    return static_cast<double>(resident) * static_cast<double>(::sysconf(_SC_PAGESIZE)) / (1024.0 * 1024.0);
}

}  // namespace arise
