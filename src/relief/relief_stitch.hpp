/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "relief/relief_mesh.hpp"

#include <memory>
#include <span>

namespace chart {

class ResourceManager;

enum class ReliefBoundaryStatus { unrelatedDatums, conflictingObservations, missingSurface, resourceLimited };

struct ReliefBoundaryIssue {
    Point start;
    Point end;
    ReliefBoundaryStatus status;
    std::string firstFrame;
    std::string secondFrame;

    bool operator==(const ReliefBoundaryIssue&) const = default;
};

// An output retains the base identity and the other base meshes touching its edge.
// Incremental calls reuse the stitched topology when those inputs are unchanged.
struct StitchedRelief {
    std::weak_ptr<const ReliefMesh> base;
    std::vector<std::weak_ptr<const ReliefMesh>> neighbors;
    std::shared_ptr<const ReliefMesh> mesh;
};

struct ReliefStitchResult {
    std::vector<StitchedRelief> tiles;
    std::vector<ReliefBoundaryIssue> issues;
};

// Worker-side operation. Reconciles only boundary triangles, keeps ENC pins,
// agrees on every shared break point, and leaves unrelated surfaces separate.
// Output is in input order. Keep the input meshes immutable.
[[nodiscard]] ReliefStitchResult stitchReliefMeshes(
    std::span<const std::shared_ptr<const ReliefMesh>> meshes, std::span<const StitchedRelief> previous = {},
    const std::shared_ptr<ResourceManager>& resources = {}, std::stop_token stop = {});

} // namespace chart
