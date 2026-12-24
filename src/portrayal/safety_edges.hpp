/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

class GDALDataset;
class OGRGeometry;
class OGRLineString;
class OGRPoint;

namespace chart {

class ChartRow;
struct ChartRecordSource;

// One stretch of a line between two encoded positions, in either direction.
using SourcePosition = std::pair<double, double>;
using SourceSegment = std::array<SourcePosition, 2>;

SourceSegment segment_at(const OGRLineString& source, int end);

// The S-57 spatial records of a feature: the isolated node of a point, and the edges of a line or area.
std::optional<std::int64_t> isolatedNode(const ChartRow& feature);
void for_each_edge(const ChartRow& feature, const std::function<void(std::int64_t)>& visit);

// Apply the shared-edge selection from S-101 DEPARE03 to an S-57 cell.
// Open the dataset with RETURN_LINKAGES and RETURN_PRIMITIVES enabled.
// Selected explicit depth contours are handled by the ordinary curve pass.
void for_each_safety_boundary(GDALDataset& dataset, double safety_contour,
                              const std::function<void(const OGRLineString&, bool dashed)>& emit);

// Visit the complete lines of S-57 edges with low positional accuracy.
void for_each_approximate_edge(GDALDataset& dataset,
                               const std::function<void(int, const OGRLineString&)>& emit);

// A disposable, disk-backed topology index for native preparation. Connection
// nodes, edges, and their depth and land roles remain available across passes.
// S-101 names no curves for its areas, so their borders are matched by position.
class EncTopology {
public:
    EncTopology(const ChartRecordSource& records, const std::filesystem::path& workspace,
                double safety_contour, std::stop_token stop);
    ~EncTopology();

    // The encoded quality of a point's position, or zero.
    [[nodiscard]] std::uint8_t nodeQuality(const ChartRow& feature) const;
    [[nodiscard]] std::set<SourceSegment> approximateSegments(const ChartRow& feature) const;
    // Parts of an S-101 border that the producer does not want drawn.
    [[nodiscard]] std::set<SourceSegment> maskedSegments(const ChartRow& feature) const;
    void safetyBoundaries(const std::function<void(const OGRLineString&, bool dashed)>& emit,
                          std::stop_token stop) const;
    void addSectorOwner(bool range, std::string_view member, std::string_view owner);
    [[nodiscard]] std::optional<std::string> sectorOwner(bool range, std::string_view member) const;
    [[nodiscard]] std::size_t buoyageAreaCount() const;
    [[nodiscard]] std::optional<int> buoyageSystem(const OGRPoint& point) const;

private:
    void indexNative(const ChartRecordSource& records, double safety_contour, std::stop_token stop);
    void curvesOf(const OGRGeometry& geometry, const std::function<void(std::int64_t)>& visit) const;
    [[nodiscard]] std::set<SourceSegment> segments(std::int64_t edge, bool approximateOnly) const;

    struct Impl;
    std::unique_ptr<Impl> data_;
};

} // namespace chart
