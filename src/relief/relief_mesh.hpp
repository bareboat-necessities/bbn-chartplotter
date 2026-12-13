/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/chart.hpp"
#include "relief/gebco_grid.hpp"
#include "relief/vertical_datum.hpp"

#include <cstddef>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <stop_token>
#include <string>

namespace chart {

enum class ReliefMaterial : std::uint32_t { inferred, land, water };

struct ReliefVertex {
    // Local Web Mercator east and north coordinates, with signed elevation in metres.
    float x, y, elevation;
    // Normal in east, north, up order.
    float nx, ny, nz;
    ReliefMaterial material{ReliefMaterial::inferred};
    // Signed source elevation for continuous inferred land/water shading
    // across a face. Chart masks supply explicit material independently.
    float classificationElevation{std::numeric_limits<float>::quiet_NaN()};
};

// How a source's elevations reached a mesh's datum frame.
enum class DatumStatus : std::uint8_t {
    identity,    // Already in the frame.
    transformed, // Moved into the frame by the datum model.
    partial,     // Used where the model reaches; left out elsewhere.
    unavailable  // Left out: no model relates its datum to the frame here.
};

struct ReliefProvenance {
    std::string source;
    std::string datum;          // VerticalDatum::id of the source's elevations.
    DatumStatus status{DatumStatus::identity};
    std::uint32_t used{};       // Samples or observations fused into the physical surface.
    // Physical samples or observations omitted because a transformation was unavailable.
    std::uint32_t omitted{};
    float uncertainty{};        // Largest separation uncertainty used, in metres; NaN if unstated.
    bool continued{};           // Used a tidal surface continued over land.

    bool operator==(const ReliefProvenance&) const = default;
};

struct ReliefBoundaryPin {
    std::uint32_t index;
    float shallowerLimit;
    bool fixed; // A measured value, as distinct from a conservative depth limit.
    bool nominalCoast; // Only the drawn surface was pinned.
};

// The source grid underlying a simplified offshore surface. Width includes
// the one-knot halo used by the dense mesh's lighting. Rows run north to south.
struct OffshoreElevationGrid {
    std::uint32_t width{};
    std::vector<float> elevations{};
    bool stitched{};
    bool visualOnly{};
    [[nodiscard]] double elevationAt(Point local, Bounds bounds) const;
};

struct ReliefMesh {
    Bounds bounds;
    Point origin;
    // The drawn surface can include native DEM land where the physical
    // frame is unavailable. The charted coastline is drawn at nominal zero.
    std::vector<ReliefVertex> vertices;
    std::vector<std::uint32_t> indices;
    float minimumElevation{}, maximumElevation{};
    // Consecutive pairs of charted shoreline endpoints at nominal elevation zero.
    std::vector<ReliefVertex> shorelines{};
    // The physical elevation of each vertex in the frame, NaN where no source
    // gives one. Charted soundings, drying heights and least depths are kept here
    // and in the drawn elevation alike; the shoreline convention changes neither.
    std::vector<float> physical{};
    // VerticalDatum::id of every physical elevation, and the model that related other datums to it.
    std::string frame{};
    std::string model{};
    std::vector<ReliefProvenance> provenance{};
    std::vector<ReliefBoundaryPin> boundaryPins{}; // Sorted by index, immutable after preparation.
    std::vector<std::string> sharedEdgeModels{}; // Additional datum models used on a stitched boundary.
    OffshoreElevationGrid offshoreGrid{};
    [[nodiscard]] double physicalOnTriangle(std::array<std::uint32_t, 3> indices,
                                            std::array<double, 3> weights) const;
};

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

// Raster inputs that can share the error-bounded offshore mesh path if their
// fused surface is completely submerged, covered and free of ENC constraints.
[[nodiscard]] bool offshoreRasterInputs(std::span<const ReliefRaster> rasters, const VerticalDatum& datum);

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

struct ReliefObservationSource {
    VerticalDatum datum;
    std::string name;
};

// The datum every physical elevation of a mesh is expressed in. Sources in
// another datum are moved into it with the model before they are fused, or
// left out where the model cannot relate them.
struct ReliefFrame {
    VerticalDatum datum;
    const VerticalDatumModel* model{};
    // Indexed by ReliefControl::datum. A control naming no entry is left out.
    std::span<const ReliefObservationSource> observations{};
};

struct ReliefContourSegment {
    Point start;
    Point end;
    float elevation;
};

struct ReliefSurfaceMask {
    std::span<const unsigned char> landWkb;
    std::span<const unsigned char> waterWkb;
    // Exact chart coverage with no-data areas subtracted.
    // It blocks material from later resolution groups, even where this chart
    // asserts neither land nor water. Groups are passed finest first.
    std::span<const unsigned char> coverageWkb{};
    std::size_t resolutionGroup{};
};

// Charted depth samples hold their encoded elevations. Between samples,
// local regional bathymetry shape can soften charted interpolation. The DEM
// supplies inland heights, with the charted shoreline drawn at nominal zero.
// Every physical elevation is expressed in the frame's datum. Native DEM
// heights can shade dry land where a datum conversion is unavailable.
// Sources should include two mesh intervals of padding around the tile.
// Unavailable water is clipped from the mesh by datumMasks, using landWkb
// for unavailable areas and waterWkb for authoritative coverage.
ReliefMesh prepareReliefMesh(Bounds tile, const ReliefFrame& frame, std::span<const ReliefRaster> rasters,
                             int gridIntervals, std::stop_token stop = {},
                             std::span<const ReliefControl> controls = {},
                             std::span<const ReliefContourSegment> shorelines = {},
                             std::span<const ReliefSurfaceMask> surfaceMasks = {},
                             std::span<const ReliefSurfaceMask> datumMasks = {}, bool allowOffshoreDecimation = true);

// Relief meshes are stored by a key over all their inputs. A missing,
// damaged or foreign file reads as nothing; writes are atomic.
std::optional<ReliefMesh> readReliefMesh(const std::filesystem::path& path, bool markUsed = true);
void writeReliefMesh(const std::filesystem::path& path, const ReliefMesh& mesh);

} // namespace chart
