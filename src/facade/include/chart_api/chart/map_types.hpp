#pragma once
#include "view.hpp"
#include "display_layers.hpp"
#include <cstdint>
namespace chart {
using chart_api::chart::Point;
using chart_api::chart::Bounds;
using chart_api::chart::ReliefPresentation;
using chart_api::chart::ReliefStyle;
using chart_api::chart::View;

constexpr double worldWidth = 40075016.68557849;
constexpr double metersPerDegree = worldWidth / 360.0;
constexpr double maximumLatitude = 85.0511287798066;

inline Point mercator(double longitude, double latitude) {
    constexpr double radians = 0.017453292519943295;
    return {longitude * metersPerDegree,
            std::asinh(std::tan(std::clamp(latitude, -maximumLatitude, maximumLatitude) * radians)) *
                metersPerDegree / radians};
}

constexpr std::uint32_t color(unsigned r, unsigned g, unsigned b, unsigned a = 255) {
    return (a << 24U) | (b << 16U) | (g << 8U) | r;
}

}
