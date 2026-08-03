#pragma once
#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>

namespace arise {

using Timestamp = std::chrono::system_clock::time_point;
using Duration = std::chrono::milliseconds;
using EventId = std::uint64_t;

namespace utility {
    inline std::string_view trim(std::string_view s) noexcept {
        while(!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
        while(!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
        return s;
    }
    
    inline std::string to_lower(std::string_view s) {
        std::string r(s);
        std::transform(r.begin(), r.end(), r.begin(), [](unsigned char c){
            return static_cast<char>(std::tolower(c));
        });
        return r;
    }
} // namespace utility

} // namespace arise
