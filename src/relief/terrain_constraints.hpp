/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "relief/gebco_grid.hpp"
#include "relief/vertical_datum.hpp"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <string>

namespace chart {

enum class ReliefRasterKind { regional, encDepth, landDem };

// Regional sources with a nominal or survey-specific vertical reference may
// provide visual terrain where chart masks do not classify the surface.
enum class ReliefNativePreview { none, combined, surveyedWater, surveyedCoastalWater, estimatedCoastalWater };

constexpr bool isSurveyPreview(ReliefNativePreview preview) {
    return preview == ReliefNativePreview::surveyedWater || preview == ReliefNativePreview::surveyedCoastalWater;
}

constexpr bool isMarinePreview(ReliefNativePreview preview) {
    return isSurveyPreview(preview) || preview == ReliefNativePreview::estimatedCoastalWater;
}

// Certified by a full scan of an unmasked, unscaled, finite Float32 grid.
enum class ReliefRasterCoverage { unchecked, dense, positive, nonPositive };

struct ReliefRaster {
    std::filesystem::path path;
    bool landOnly{};
    ReliefRasterKind kind{ReliefRasterKind::regional};
    // The datum of the raster's elevations. Its units and sign are read from
    // the file; neither stands in for a datum transformation.
    VerticalDatum datum{};
    // Names the source in provenance, e.g. "ETOPO 2022" or an ENC cell.
    std::string source{};
    // Identifies this copy of the file (size and times), so a replaced
    // download with the same path is never mistaken for the old one.
    std::string identity{};
    // Optional WKB with the exact support of a normalized ENC depth surface.
    std::filesystem::path footprint{};

    ReliefRasterCoverage coverage{};
    ReliefNativePreview nativePreview{};
    std::optional<GebcoTypeIdentifiers> gebcoTypes{};
    bool operator==(const ReliefRaster&) const = default;
};

enum class ReliefControlKind { depth, depthLimit, landElevation };

// Positions are global Web Mercator coordinates. Elevations are signed
// metres in the datum of ReliefFrame::observations[datum].
struct ReliefControl {
    Point position;
    float elevation;
    ReliefControlKind kind;
    std::uint16_t datum{};
    // Zero-based record ordinal in the generation that prepared this control.
    // Generated and synthetic controls use the sentinel.
    std::uint32_t sourceOrdinal{std::numeric_limits<std::uint32_t>::max()};
};

struct ReliefContourSegment {
    Point start;
    Point end;
    float elevation;
};

} // namespace chart
