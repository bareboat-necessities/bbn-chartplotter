#pragma once
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <variant>

namespace chart_api::chart {
struct GeoPosition {
    double latitude{}, longitude{};
    bool operator==(const GeoPosition&) const = default;
};
struct GeoBounds {
    double west{}, south{}, east{}, north{};
    bool operator==(const GeoBounds&) const = default;
};
using UtcTime = std::chrono::system_clock::time_point;
enum class OperationId : std::uint64_t {};
enum class ErrorCode {
    invalidArgument,
    invalidState,
    unsupported,
    unavailable,
    noCoverage,
    offline,
    network,
    storage,
    insufficientSpace,
    incompatiblePack,
    agreementRequired,
    corruptData,
    resourceLimit,
    rendering,
    cancelled,
    internal
};
struct Error {
    ErrorCode code;
    std::string message;
};
template <class T> class [[nodiscard]] Result {
    std::variant<T, Error> data;

public:
    Result(T value) : data(std::move(value)) {}
    Result(Error error) : data(std::move(error)) {}
    explicit operator bool() const noexcept { return data.index() == 0; }
    T& value() & { return std::get<0>(data); }
    const T& value() const& { return std::get<0>(data); }
    T&& value() && { return std::get<0>(std::move(data)); }
    const Error& error() const { return std::get<1>(data); }
};
template <> class [[nodiscard]] Result<void> {
    std::optional<Error> failure;

public:
    Result() = default;
    Result(Error error) : failure(std::move(error)) {}
    explicit operator bool() const noexcept { return !failure; }
    void value() const {
        if (failure)
            throw std::bad_optional_access();
    }
    const Error& error() const { return failure.value(); }
};
} // namespace chart_api::chart
