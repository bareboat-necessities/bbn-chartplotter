/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

namespace chart_api::chart {
enum class PixelSpace { logical, framebuffer };

struct Point {
    double x{};
    double y{};

    bool operator==(const Point&) const = default;
};

struct Bounds {
    double west{std::numeric_limits<double>::infinity()};
    double south{std::numeric_limits<double>::infinity()};
    double east{-std::numeric_limits<double>::infinity()};
    double north{-std::numeric_limits<double>::infinity()};

    [[nodiscard]] bool valid() const {
        return std::isfinite(west) && std::isfinite(south) && std::isfinite(east) && std::isfinite(north) &&
               west <= east && south <= north;
    }
    void include(Point point) {
        west = std::min(west, point.x);
        south = std::min(south, point.y);
        east = std::max(east, point.x);
        north = std::max(north, point.y);
    }
    void merge(Bounds other) {
        if (other.valid()) {
            include({other.west, other.south});
            include({other.east, other.north});
        }
    }
    [[nodiscard]] bool intersects(Bounds other) const {
        return west <= other.east && east >= other.west && south <= other.north && north >= other.south;
    }
    [[nodiscard]] bool contains(Bounds other) const {
        return west <= other.west && other.east <= east && south <= other.south && other.north <= north;
    }
    [[nodiscard]] Point center() const { return {(west + east) * 0.5, (south + north) * 0.5}; }

    bool operator==(const Bounds&) const = default;
};

enum class ReliefPresentation { automatic, standard, shaded, nautical3d, exploration };

struct ReliefStyle {
    double tiltThreshold{60.0};
    float landExaggeration{2.0F};
    float depthExaggeration{12.0F};
    ReliefPresentation mode{ReliefPresentation::automatic};
    float shadeStrength{1.0F};
    float lightAzimuth{315.0F};
    float lightElevation{20.0F};
    float opacity{1.0F};
    float lodErrorPixels{6.0F};
    bool showLand{true};
    bool showWater{true};
    bool showLabels{true};
    bool showAids{true}; // Buoys, their mooring chains and lighthouses.

    bool operator==(const ReliefStyle&) const = default;
};

struct View {
    Point center;
    double metersPerPixel{1.0}; // Per logical window pixel.
    double rotation{};          // Clockwise chart rotation, in degrees.
    double tilt{};              // Tilt from overhead, in degrees.
    bool retainRelief{};        // Carry the previous mode through the tilt hysteresis band.
    ReliefStyle relief{};

    bool operator==(const View&) const = default;
};

using Pixel = Point;
struct Viewport {
    double x{}, y{}, width{}, height{};
    bool operator==(const Viewport&) const = default;
};
} // namespace chart_api::chart
