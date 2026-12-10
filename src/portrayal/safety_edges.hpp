/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

class GDALDataset;
class OGRLineString;
class OGRPoint;

namespace chart {

struct ChartRecordSource;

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
class EncTopology {
public:
    EncTopology(const ChartRecordSource& records, const std::filesystem::path& workspace,
                double safety_contour, std::stop_token stop);
    ~EncTopology();

    [[nodiscard]] std::uint8_t nodeQuality(int node) const;
    void approximateEdge(int edge, const std::function<void(const OGRLineString&)>& emit) const;
    void safetyBoundaries(const std::function<void(const OGRLineString&, bool dashed)>& emit,
                          std::stop_token stop) const;
    void beginSectorOwners();
    void addSectorOwner(bool range, std::string_view member, std::string_view owner);
    void finishSectorOwners();
    [[nodiscard]] std::optional<std::string> sectorOwner(bool range, std::string_view member) const;
    [[nodiscard]] std::size_t buoyageAreaCount() const;
    [[nodiscard]] std::optional<int> buoyageSystem(const OGRPoint& point) const;

private:
    struct Impl;
    std::unique_ptr<Impl> data_;
};

} // namespace chart
