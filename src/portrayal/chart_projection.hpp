/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace chart {

// Spherical Mercator in local metres at the S-57 chart's reference latitude.
class Projection {
public:
    static constexpr double radians_per_degree = std::numbers::pi / 180;
    static constexpr double earth_radius = 6'378'137;
    static constexpr double maximum_latitude = 85.0511287798;

    struct Position {
        double x;
        double y;
    };

    Projection(double longitude, double latitude)
        : longitude_(longitude), northing_(northing(latitude)),
          metres_(earth_radius * std::cos(bounded_latitude(latitude) * radians_per_degree)) {}

    Position operator()(double longitude, double latitude) const {
        if (!std::isfinite(longitude) || !std::isfinite(latitude) || std::abs(latitude) > 90) {
            const auto missing = std::numeric_limits<double>::quiet_NaN();
            return {missing, missing};
        }
        return {std::remainder(longitude - longitude_, 360.0) * radians_per_degree * metres_, y(latitude)};
    }

    // Graticule coordinates stay continuous through the date line. Wrap only
    // for labels and for geographic features crossing the chart origin's seam.
    double unwrapped_x(double longitude) const {
        return (longitude - longitude_) * radians_per_degree * metres_;
    }
    double y(double latitude) const {
        return (northing(latitude) - northing_) * metres_;
    }
    double unwrapped_longitude(double x) const {
        return longitude_ + x / (radians_per_degree * metres_);
    }
    double latitude(double y) const {
        return bounded_latitude(std::atan(std::sinh(y / metres_ + northing_)) / radians_per_degree);
    }

private:
    static double bounded_latitude(double latitude) {
        return std::clamp(latitude, -maximum_latitude, maximum_latitude);
    }

    static double northing(double latitude) {
        return std::asinh(std::tan(bounded_latitude(latitude) * radians_per_degree));
    }

    double longitude_;
    double northing_;
    double metres_;
};

} // namespace chart
