#pragma once
#include "arise/core/error.hpp"
#include <optional>
#include <variant>

namespace arise {

template<class T> 
class Result final {
public:
    Result(T v) : data_(std::move(v)) {}
    Result(Error e) : data_(std::move(e)) {}

    [[nodiscard]] explicit operator bool() const noexcept { return std::holds_alternative<T>(data_); }
    [[nodiscard]] T const& value() const & { return std::get<T>(data_); }
    [[nodiscard]] T& value() & { return std::get<T>(data_); }
    [[nodiscard]] T value() && { return std::move(std::get<T>(data_)); }
    [[nodiscard]] Error const& error() const { return std::get<Error>(data_); }

private:
    std::variant<T, Error> data_;
};

template<> 
class Result<void> final {
public:
    Result() = default;
    Result(Error e) : error_(std::move(e)) {}

    [[nodiscard]] explicit operator bool() const noexcept { return !error_; }
    [[nodiscard]] Error const& error() const { return *error_; }

private:
    std::optional<Error> error_;
};

} // namespace arise
