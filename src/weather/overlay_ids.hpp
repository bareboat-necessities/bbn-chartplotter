#pragma once

#include <cstdint>

namespace chart_api::chart::forecast {
// Batch ids below 2^48 belong to the application. Managed groups start at
// 2^48 and navigation objects count down from UINT64_MAX.
inline constexpr std::uint64_t firstId = 1ULL << 60;
inline constexpr bool weatherId(std::uint64_t id) {
    return id >= firstId && id < firstId + 65536;
}
} // namespace chart_api::chart::forecast
