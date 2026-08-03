#pragma once
#include "arise/core/error.hpp"
#include "arise/core/result.hpp"
#include "arise/core/utility.hpp"
#include <map>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <variant>

namespace arise {

using ConfigValue = std::variant<bool, std::int64_t, double, std::string>;
using ConfigSnapshot = std::map<std::string, ConfigValue, std::less<>>;

class ConfigurationManager final {
public:
    Result<void> set(std::string key, ConfigValue value) {
        if (utility::trim(key).empty()) return Error(ErrorCode::invalid_argument, "configuration key is empty");
        std::unique_lock l(mutex_);
        values_[std::move(key)] = std::move(value);
        return {};
    }

    Result<ConfigValue> get(std::string_view key) const {
        std::shared_lock l(mutex_);
        auto it = values_.find(key);
        if (it == values_.end()) return Error(ErrorCode::not_found, "configuration key was not found");
        return it->second;
    }

    [[nodiscard]] ConfigSnapshot snapshot() const {
        std::shared_lock l(mutex_);
        return values_;
    }

private:
    mutable std::shared_mutex mutex_;
    ConfigSnapshot values_;
};

} // namespace arise
