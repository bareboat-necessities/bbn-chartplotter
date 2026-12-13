/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace chart::regional_detail {

inline constexpr int emodnetSamplesPerDegree = 960;

struct EmodnetAxis {
    int first;
    int stop;
    int stride;
    double origin;

    [[nodiscard]] int size() const { return 1 + (stop - first) / stride; }
    [[nodiscard]] double centre(int index) const {
        return origin + (first + index * stride + 0.5) / emodnetSamplesPerDegree;
    }
};

struct EmodnetWindow {
    EmodnetAxis longitude, latitude;

    [[nodiscard]] bool matches(int width, int height, const std::array<double, 6>& transform) const {
        if (width != longitude.size() || height != latitude.size()) return false;
        const double step = static_cast<double>(longitude.stride) / emodnetSamplesPerDegree;
        const std::array expected{longitude.centre(0) - step * 0.5, step, 0.,
                                  latitude.centre(height - 1) + step * 0.5, 0., -step};
        for (std::size_t i = 0; i < transform.size(); ++i) {
            // ERDDAP writes decimal axes and GDAL reconstructs the affine transform.
            if (!(std::abs(transform[i] - expected[i]) < 1e-7)) return false;
        }
        return true;
    }
};

inline EmodnetWindow emodnetWindow(Bounds request, Bounds coverage) {
    constexpr double targetSamples = 250;
    const double span = std::max(std::min(request.east, coverage.east) - std::max(request.west, coverage.west),
                                 std::min(request.north, coverage.north) - std::max(request.south, coverage.south));
    const int stride = std::max(1, static_cast<int>(std::ceil(span * emodnetSamplesPerDegree / targetSamples)));
    const auto axis = [stride](double lower, double upper, double origin, double limit) {
        const int last = static_cast<int>((limit - origin) * emodnetSamplesPerDegree) - 1;
        const double firstPixel = (std::max(lower, origin) - origin) * emodnetSamplesPerDegree - 0.5;
        const double lastPixel = (std::min(upper, limit) - origin) * emodnetSamplesPerDegree - 0.5;
        // Keep the shared native lattice and give the sampler a one-stride halo.
        const int first = std::max(0, (static_cast<int>(std::floor(firstPixel / stride)) - 1) * stride);
        const int stop = std::min(last, (static_cast<int>(std::ceil(lastPixel / stride)) + 1) * stride);
        return EmodnetAxis{first, stop, stride, origin};
    };
    return {axis(request.west, request.east, coverage.west, coverage.east),
            axis(request.south, request.north, coverage.south, coverage.north)};
}

struct ChsGrid {
    double west, north;
    double dx, dy;
};

// GeoServer's WCS 2.0.1 DescribeCoverage, in EPSG:3857 metres.
inline constexpr ChsGrid chsFine{-20'026'366.84067504, 20'048'994.780289732, 19.098649920773468, 19.12019315728815};
inline constexpr ChsGrid chsOverview{-20'026'299.99514532, 20'049'195.543083742,
                                     152.78970935710663, 152.96205582449275};
inline constexpr int chsSamples = 256;

struct ChsWindow {
    Bounds bounds;
    ChsGrid grid;
    int columns{}, rows{};

    [[nodiscard]] bool scaled() const { return columns > 0; }
    [[nodiscard]] bool matches(int width, int height, const std::array<double, 6>& transform) const {
        const auto axisMatches = [this](double lower, double upper, double requestLow, double requestHigh,
                                        double pitch, double native, double origin) {
            // WCS crop rounding can move an outer edge by up to two native pixels
            // after scaling. The returned footprint must still overlap the request.
            const double pad = 2 * native;
            if (!(upper > requestLow && lower < requestHigh &&
                  lower >= requestLow - pad && upper <= requestHigh + pad)) return false;
            const auto onLattice = [origin, native](double coordinate) {
                return std::abs(std::remainder(coordinate - origin, native)) < native * 1e-5;
            };
            if (scaled()) return onLattice(lower) && onLattice(upper) && pitch >= native * 0.5;
            return std::abs(pitch - native) < native * 1e-6 && onLattice(lower + pitch * 0.5);
        };
        if (width < 1 || height < 1 || width > chsSamples + 4 || height > chsSamples + 4 ||
            (scaled() && (width != columns || height != rows)) ||
            transform[2] != 0 || transform[4] != 0 || !(transform[1] > 0 && transform[5] < 0)) return false;
        const double right = transform[0] + width * transform[1];
        const double bottom = transform[3] + height * transform[5];
        return axisMatches(transform[0], right, bounds.west, bounds.east, transform[1], grid.dx, grid.west) &&
               axisMatches(bottom, transform[3], bounds.south, bounds.north, -transform[5], grid.dy, grid.north);
    }
};

inline ChsWindow chsWindow(Bounds projected, ChsGrid grid) {
    const double columns = (projected.east - projected.west) / grid.dx;
    const double rows = (projected.north - projected.south) / grid.dy;
    if (std::max(columns, rows) <= chsSamples) return {projected, grid};
    const auto scale = [](double pixels) { return static_cast<int>(std::clamp(std::ceil(pixels), 1., 256.)); };
    return {projected, grid, scale(columns), scale(rows)};
}

struct LinzRange {
    int first, count;
};

inline LinzRange linzOutputRange(double targetOrigin, double targetStep, int targetSize,
                                 double sourceOrigin, int sourceSize) {
    const auto outputPixel = [&](double edge) {
        const double index = std::ceil((edge - targetOrigin) / targetStep - 0.5);
        return static_cast<int>(std::clamp(index, 0., static_cast<double>(targetSize)));
    };
    const int first = outputPixel(sourceOrigin);
    const int last = outputPixel(sourceOrigin + sourceSize);
    return {first, last - first};
}

inline int linzSourceCell(double targetOrigin, double targetStep, int outputIndex,
                          double sourceOrigin, int sourceSize, int sampledSize) {
    const double centre = targetOrigin - sourceOrigin + (outputIndex + 0.5) * targetStep;
    const double index = std::floor(centre * sampledSize / sourceSize);
    return static_cast<int>(std::clamp(index, 0., static_cast<double>(sampledSize - 1)));
}

inline constexpr double ausBathyTopoSpacing = 0.0025;
inline constexpr int ausBathyTopoColumns = 32'000;
inline constexpr int ausBathyTopoRows = 20'800;
inline constexpr int ausBathyTopoCropLimit = 384;

struct AusBathyTopoWindow {
    int x, y, width, height;
};

inline std::optional<AusBathyTopoWindow> ausBathyTopoWindow(Bounds request, Bounds coverage) {
    const auto west = std::max(request.west, coverage.west);
    const auto east = std::min(request.east, coverage.east);
    const auto south = std::max(request.south, coverage.south);
    const auto north = std::min(request.north, coverage.north);
    if (!(west < east && south < north)) return std::nullopt;
    const auto axis = [](double lower, double upper, int dimension) {
        // One native pixel gives the relief sampler a halo where the COG has
        // coverage. Small tolerances keep exact edge requests on the lattice.
        constexpr double tolerance = 1e-8;
        const int first = std::max(0, static_cast<int>(std::floor(lower / ausBathyTopoSpacing + tolerance)) - 1);
        const int stop = std::min(dimension, static_cast<int>(std::ceil(upper / ausBathyTopoSpacing - tolerance)) + 1);
        return std::pair{first, stop - first};
    };
    const auto [x, width] = axis(west - coverage.west, east - coverage.west, ausBathyTopoColumns);
    const auto [y, height] = axis(coverage.north - north, coverage.north - south, ausBathyTopoRows);
    if (width < 1 || height < 1 || width > ausBathyTopoCropLimit || height > ausBathyTopoCropLimit) return std::nullopt;
    return AusBathyTopoWindow{x, y, width, height};
}

} // namespace chart::regional_detail
