#pragma once
#include "processing.hpp"
#include <numbers>
#include <stdexcept>
#include <cmath>
namespace chart::app {
inline RadiusSelection radiusSelectionFor(double longitude, double latitude, double nauticalMiles, std::string_view flag) {
    if (!std::isfinite(longitude) || !std::isfinite(latitude) || !std::isfinite(nauticalMiles) || std::abs(longitude) > 180 || std::abs(latitude) > 85 || nauticalMiles <= 0 || nauticalMiles > 500) {
        throw std::invalid_argument(std::string(flag) + " requires a map center and a radius greater than 0 and at most 500 NM");
    }
    constexpr double radians = std::numbers::pi / 180;
    constexpr double earthRadiusMetres = 6'371'008.8;
    const double radius = nauticalMiles * 1852 / earthRadiusMetres;
    const double latitudeSpan = radius / radians;
    const double south = std::max(-90.0, latitude - latitudeSpan);
    const double north = std::min(90.0, latitude + latitudeSpan);
    if (south == -90 || north == 90) return {{longitude, latitude}, {-180, south, 180, north}, nauticalMiles};
    const double longitudeSpan = std::asin(std::sin(radius) / std::cos(latitude * radians)) / radians;
    return {{longitude, latitude}, {std::remainder(longitude - longitudeSpan, 360.0), south,
            std::remainder(longitude + longitudeSpan, 360.0), north}, nauticalMiles};
}
}
