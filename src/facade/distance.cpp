#include <chart_api/chart/distance.hpp>

#include <atomic>
#include <format>

namespace chart_api::chart {
namespace {
std::atomic selected{DistanceUnit::nauticalMiles};
} // namespace

void setDistanceUnit(DistanceUnit unit) noexcept { selected.store(unit, std::memory_order_relaxed); }

DistanceUnit distanceUnit() noexcept { return selected.load(std::memory_order_relaxed); }

std::string distanceText(double metres) {
    const auto unit = distanceUnit();
    const bool metric = unit == DistanceUnit::kilometres, statute = unit == DistanceUnit::statuteMiles;
    const double length = metric ? 1000 : statute ? 1609.344 : 1852;
    const auto value = metres / length;
    if (value < (metric ? 1 : 0.1))
        return statute ? std::format("{:.0f} ft", metres / 0.3048) : std::format("{:.0f} m", metres);
    const auto name = metric ? "km" : statute ? "mi" : "NM";
    return value < 10 ? std::format("{:.2f} {}", value, name) : std::format("{:.1f} {}", value, name);
}
} // namespace chart_api::chart
