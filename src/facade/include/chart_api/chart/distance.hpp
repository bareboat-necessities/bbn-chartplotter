#pragma once
#include <string>

namespace chart_api::chart {
// The unit of the distances that the ruler, routes and the object search write.
// One setting for the process, like the language. Call it on the UI thread.
enum class DistanceUnit { nauticalMiles, kilometres, statuteMiles };
void setDistanceUnit(DistanceUnit) noexcept;
DistanceUnit distanceUnit() noexcept;
// A short distance is in metres, or in feet with statute miles.
std::string distanceText(double metres);
} // namespace chart_api::chart
