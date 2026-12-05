#pragma once

#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace cpdm {

enum class ErrorCode : int {
    InvalidArgument = 1,
    NotFound = 2,
    Conflict = 3,
    Io = 4,
    Network = 5,
    Internal = 6,
    NotSupported = 7
};

struct Error {
    int code = 0;
    std::string message;
};

inline Error make_error(ErrorCode code, std::string message) {
    return Error{static_cast<int>(code), std::move(message)};
}

template <class T>
class Result {
public:
    Result(T value) : value_(std::move(value)) {}
    Result(Error error) : value_(std::move(error)) {}

    bool ok() const noexcept { return std::holds_alternative<T>(value_); }
    explicit operator bool() const noexcept { return ok(); }

    T &value() & {
        return std::get<T>(value_);
    }
    const T &value() const & {
        return std::get<T>(value_);
    }
    T &&value() && {
        return std::get<T>(std::move(value_));
    }

    const Error &error() const & {
        return std::get<Error>(value_);
    }
    Error &&error() && {
        return std::get<Error>(std::move(value_));
    }

private:
    std::variant<T, Error> value_;
};

template <>
class Result<void> {
public:
    Result() = default;
    Result(Error error) : error_(std::move(error)), ok_(false) {}

    bool ok() const noexcept { return ok_; }
    explicit operator bool() const noexcept { return ok_; }
    const Error &error() const noexcept { return error_; }

private:
    Error error_{};
    bool ok_ = true;
};

template <class T>
Result<T> fail(ErrorCode code, std::string message) {
    return Result<T>(make_error(code, std::move(message)));
}

inline Result<void> fail(ErrorCode code, std::string message) {
    return Result<void>(make_error(code, std::move(message)));
}

} // namespace cpdm
