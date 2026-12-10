/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>
#include <vector>

class OGRGeometry;

namespace chart {

class ResourceManager;

// Move each continuous WGS 84 geometry part into the world copy nearest
// referenceLongitude. Align polygon holes to their exterior. Preserve Z and M.
[[nodiscard]] std::unique_ptr<OGRGeometry> unwrapSpatialGeometry(
    const OGRGeometry& geometry, double referenceLongitude);

// Immutable polygon arrangement input for one bounded geographic partition.
// Finish adding areas before the first visit. A partition belongs to one thread.
class SpatialPartition {
public:
    explicit SpatialPartition(double referenceLongitude, std::shared_ptr<ResourceManager> resources = {});
    ~SpatialPartition();

    // One caller-defined identifier per area, which can be multipart.
    void add(const OGRGeometry& area, std::size_t region);

    // Perform an indexed, exact point lookup without decoding any features or
    // creating geometry pieces. The result is sorted and contains each
    // covering region once. This includes all areas touching the point.
    [[nodiscard]] std::vector<std::size_t> covering(double longitude, double latitude) const;

    // Emit connected parts of the subject in their original dimension. Region
    // identifiers are sorted and unique. Empty means uncovered. Partial overlaps
    // are split exactly. A line lying on a coincident boundary and a point on a
    // boundary are covered by all incident areas. An isolated touch of a line
    // or polygon does not create a new lower-dimensional part.
    // Keep any authoritative feature-wide datum outside this partition.
    using Visitor = std::function<void(const OGRGeometry&, std::span<const std::size_t>)>;
    void visit(const OGRGeometry& subject, const Visitor& visitor, std::stop_token stop = {}) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
