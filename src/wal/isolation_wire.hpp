#pragma once
// Private protocol between arised and arise-plugin-host. Both ends are built
// from the same tree and run on the same machine, so values are sent in native
// byte order. Every frame is [u32 length][payload].
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <sys/socket.h>
#include <vector>

namespace arise::wal::wire {

constexpr std::uint32_t kMaxFrame = 256U * 1024U * 1024U;
constexpr int kDataFd = 3;
constexpr int kControlFd = 4;

enum class Op : std::uint8_t {
    Initialize, Configure, Acquire, Release, Start, Pause, Resume, Stop, Shutdown, Quit,
    Health, Metrics, Graph, Escalation, Recovery, Resources, Calibrate, Action,
    TelemetryKeys, QosHints, CreateBackend, DestroyBackend, Load, Unload,
    OutputCount, Infer, Inputs
};

class Writer {
public:
    template <typename T> void put(const T value) {
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&value);
        data_.insert(data_.end(), bytes, bytes + sizeof(T));
    }
    void bytes(const void* source, const std::size_t size) {
        put<std::uint64_t>(size);
        const auto* begin = static_cast<const std::uint8_t*>(source);
        if (size != 0) data_.insert(data_.end(), begin, begin + size);
    }
    void str(const char* value) {
        put<std::uint8_t>(value != nullptr);
        if (value != nullptr) bytes(value, std::strlen(value));
    }
    void str(const std::string& value) { put<std::uint8_t>(1); bytes(value.data(), value.size()); }
    [[nodiscard]] const std::vector<std::uint8_t>& data() const { return data_; }

private:
    std::vector<std::uint8_t> data_;
};

// Reading past the end yields zeros and clears ok(); callers check once.
class Reader {
public:
    explicit Reader(std::vector<std::uint8_t> data) : data_(std::move(data)) {}
    template <typename T> T get() {
        T value{};
        if (at_ + sizeof(T) > data_.size()) { ok_ = false; at_ = data_.size(); return value; }
        std::memcpy(&value, data_.data() + at_, sizeof(T));
        at_ += sizeof(T);
        return value;
    }
    std::vector<std::uint8_t> bytes() {
        const auto size = get<std::uint64_t>();
        if (size > data_.size() - at_) { ok_ = false; at_ = data_.size(); return {}; }
        std::vector<std::uint8_t> out(data_.begin() + static_cast<std::ptrdiff_t>(at_),
                                      data_.begin() + static_cast<std::ptrdiff_t>(at_ + size));
        at_ += size;
        return out;
    }
    std::optional<std::string> str() {
        if (get<std::uint8_t>() == 0) return std::nullopt;
        const auto raw = bytes();
        return std::string(raw.begin(), raw.end());
    }
    std::string text() { return str().value_or(std::string{}); }
    [[nodiscard]] bool ok() const { return ok_; }

private:
    std::vector<std::uint8_t> data_;
    std::size_t at_{0};
    bool ok_{true};
};

inline bool send_all(const int fd, const void* data, std::size_t size) {
    const auto* at = static_cast<const std::uint8_t*>(data);
    while (size != 0) {
        const auto sent = ::send(fd, at, size, MSG_NOSIGNAL);
        if (sent < 0 && errno == EINTR) continue;
        if (sent <= 0) return false;
        at += sent;
        size -= static_cast<std::size_t>(sent);
    }
    return true;
}

inline bool send_frame(const int fd, const std::vector<std::uint8_t>& payload) {
    if (payload.size() > kMaxFrame) return false;
    const auto size = static_cast<std::uint32_t>(payload.size());
    return send_all(fd, &size, sizeof size) && send_all(fd, payload.data(), payload.size());
}

}  // namespace arise::wal::wire
