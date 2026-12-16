#pragma once
#include <cstdint>
#include <string_view>

namespace osea {
// Catalog identities are independent of the frame vocabulary and of a
// consumer's database codes. The product identifier names the current format.
enum class Producer : std::uint8_t { OpenStreetMap = 1 };
enum class Product : std::uint8_t { EuropeanCharts = 1 };
inline constexpr std::string_view producerName = "© OpenStreetMap contributors";
inline constexpr std::string_view productName = "osea-v4";
} // namespace osea
