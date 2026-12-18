/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/portrayal_settings.hpp"
#include "portrayal/scene.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>

namespace chart {

class AreaGeometryCache;
struct Chart1Patterns;
struct ChartDataset;
struct ChartRecordSource;

class NoDrawableGeometry : public std::runtime_error {
public:
    NoDrawableGeometry() : std::runtime_error("The S-57 cell has no supported drawable geometry") {}
};

// GDAL S-57 preserves an explicitly empty numeric attribute with this sentinel.
inline constexpr int s57_empty_number = 2'147'483'641;

// An optional input/output layout for reading multiple cells in one projection.
// Coverage geometries are in projected metres and encoded as WKB.
struct EncCellLayout {
    std::optional<EncOrigin> origin;
    ChartBounds geometry_bounds;
    double metres_per_mm{};
    unsigned usage_band{};
    CellSafetyPortrayal safety{};
    std::vector<std::vector<std::uint8_t>> data_coverage;
    std::vector<std::vector<std::uint8_t>> no_data_coverage;
};

// Portray a normalized ENC dataset with updates from the base cell directory.
// Without feature_info, EncScene::features stays empty, which saves projecting
// and serialising every feature when no feature query will be made.
EncScene read_enc(const std::filesystem::path& base_cell, EncCellLayout* layout,
                  const Chart1Patterns* patterns, const PortrayalSettings& settings, bool feature_info = true,
                  const ChartDataset* ingested = nullptr, std::stop_token stop = {});

struct EncSceneConsumer {
    std::function<void(EncOrigin, double metres_per_mm, unsigned usage_band)> begin;
    std::function<void(std::span<const ChartVertex>)> triangles;
    // Six corners per catalogue pen segment (A+, A-, B+, A-, B+, B-).
    // Other consumers can keep the original map-sized triangles.
    std::function<void(std::span<const ChartVertex>)> strokes{};
    std::function<void()> beginLines;
    std::function<void(std::span<const ChartVertex>)> lines;
    std::function<void(EncPoint)> point;
    std::function<void(Sounding)> sounding;
    std::function<void(bool included, std::span<const std::uint8_t>)> coverage;
    // Marks emitted by deferred hazard rules follow ordinary source marks.
    std::function<void(EncPoint)> deferredPoint;
    std::size_t vertexBufferBytes{};
};

// Replay the source records and drain projected primitives in bounded batches.
// The returned scene contains metadata only. The staging workspace belongs to
// the caller and must be unique to this preparation.
EncScene read_enc_streamed(const std::filesystem::path& base_cell, EncCellLayout* layout,
                           const Chart1Patterns* patterns, const PortrayalSettings& settings,
                           const ChartRecordSource& records, const std::filesystem::path& workspace,
                           const EncSceneConsumer& consumer, std::stop_token stop = {},
                           AreaGeometryCache* areaGeometry = nullptr);

} // namespace chart
