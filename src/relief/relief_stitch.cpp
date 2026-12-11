/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_stitch.hpp"
#include "relief/relief_profile.hpp"
#include "scheduler/resource_manager.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <string_view>
#include <tuple>

namespace chart {
namespace {

constexpr double boundsTolerance = 1e-7;
constexpr float observationTolerance = 0.001F;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();
enum Side { west, east, south, north, sideCount };
constexpr bool vertical(Side side) { return side == west || side == east; }

struct BoundarySegment {
    double lo, hi;
    std::size_t triangle;
    std::size_t edge;
    std::uint32_t first, last;
};
using Edges = std::array<std::vector<BoundarySegment>, sideCount>;

constexpr bool same(double a, double b) { return std::abs(a - b) <= boundsTolerance; }

unsigned boundaryMask(const ReliefMesh& mesh, const ReliefVertex& vertex) {
    unsigned mask = 0;
    if (vertex.x == static_cast<float>(mesh.bounds.west - mesh.origin.x)) mask |= 1U << west;
    if (vertex.x == static_cast<float>(mesh.bounds.east - mesh.origin.x)) mask |= 1U << east;
    if (vertex.y == static_cast<float>(mesh.bounds.south - mesh.origin.y)) mask |= 1U << south;
    if (vertex.y == static_cast<float>(mesh.bounds.north - mesh.origin.y)) mask |= 1U << north;
    return mask;
}

Edges boundaryEdges(const ReliefMesh& mesh, std::stop_token stop) {
    Edges result;
    const float xmin = static_cast<float>(mesh.bounds.west - mesh.origin.x);
    const float xmax = static_cast<float>(mesh.bounds.east - mesh.origin.x);
    const float ymin = static_cast<float>(mesh.bounds.south - mesh.origin.y);
    const float ymax = static_cast<float>(mesh.bounds.north - mesh.origin.y);
    const double extent = mesh.bounds.east - mesh.bounds.west;
    const auto along = [&](const ReliefVertex& v, Side side) {
        if (vertical(side)) return v.y == ymin ? mesh.bounds.south : v.y == ymax ? mesh.bounds.north
                                                                                : mesh.origin.y + v.y;
        return v.x == xmin ? mesh.bounds.west : v.x == xmax ? mesh.bounds.east : mesh.origin.x + v.x;
    };
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        if (i % 3072 == 0 && stop.stop_requested()) return {};
        const std::array ids{mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]};
        const std::array codes{boundaryMask(mesh, mesh.vertices[ids[0]]), boundaryMask(mesh, mesh.vertices[ids[1]]),
                               boundaryMask(mesh, mesh.vertices[ids[2]])};
        for (std::size_t j = 0; j < 3; ++j) {
            const auto mask = codes[j] & codes[(j + 1) % 3];
            if (!mask) continue;
            const auto side = static_cast<Side>(std::countr_zero(mask));
            auto first = ids[j], last = ids[(j + 1) % 3];
            double lo = along(mesh.vertices[first], side), hi = along(mesh.vertices[last], side);
            if (lo > hi) {
                std::swap(first, last);
                std::swap(lo, hi);
            }
            if (hi - lo > extent * 1e-12) result[side].push_back({lo, hi, i, j, first, last});
        }
    }
    for (auto& side : result) std::ranges::sort(side, {}, &BoundarySegment::lo);
    return result;
}

struct SharedSide {
    std::size_t first{}, second{};
    Side a{}, b{};
    double offset{}, lo{}, hi{}, line{};

    [[nodiscard]] Point point(double along) const {
        return vertical(a) ? Point{line, along} : Point{along, line};
    }
};

std::vector<SharedSide> sharedSides(std::span<const std::shared_ptr<const ReliefMesh>> meshes) {
    std::vector<SharedSide> result;
    for (std::size_t i = 0; i < meshes.size(); ++i) {
        const auto a = meshes[i]->bounds;
        for (std::size_t j = i + 1; j < meshes.size(); ++j) {
            auto b = meshes[j]->bounds;
            const auto add = [&](Bounds other, double shift) {
                const double ylo = std::max(a.south, other.south), yhi = std::min(a.north, other.north);
                if (yhi > ylo + boundsTolerance) {
                    if (same(a.west, other.east)) result.push_back({i, j, west, east, 0, ylo, yhi, a.west});
                    if (same(a.east, other.west)) result.push_back({i, j, east, west, 0, ylo, yhi, a.east});
                }
                const double xlo = std::max(a.west, other.west), xhi = std::min(a.east, other.east);
                if (xhi > xlo + boundsTolerance) {
                    if (same(a.south, other.north)) result.push_back({i, j, south, north, shift, xlo, xhi, a.south});
                    if (same(a.north, other.south)) result.push_back({i, j, north, south, shift, xlo, xhi, a.north});
                }
            };
            const auto centerDelta = a.center().x - b.center().x;
            for (const double shift : {0.0, -worldWidth, worldWidth}) {
                if (std::abs(centerDelta - shift) > (a.east - a.west + b.east - b.west) * 0.5 + boundsTolerance) continue;
                add({b.west + shift, b.south, b.east + shift, b.north}, shift);
            }
        }
    }
    return result;
}

struct Sample {
    ReliefVertex vertex;
    float physical{missing};
    float limit{-std::numeric_limits<float>::infinity()};
    bool fixed{};
    bool nominalCoast{};
};

float lerpFinite(float a, float b, double fraction) {
    if (fraction == 0) return a;
    if (fraction == 1) return b;
    return std::lerp(a, b, static_cast<float>(fraction));
}

float classification(const ReliefVertex& vertex) {
    return std::isfinite(vertex.classificationElevation) ? vertex.classificationElevation : vertex.elevation;
}

Sample sample(const ReliefMesh& mesh, const BoundarySegment& edge, double along, double tolerance) {
    const bool first = std::abs(along - edge.lo) <= tolerance;
    const bool last = std::abs(along - edge.hi) <= tolerance;
    if (first || last) {
        const auto index = first && (!last || along - edge.lo <= edge.hi - along) ? edge.first : edge.last;
        const auto pin = std::ranges::lower_bound(mesh.boundaryPins, index, {}, &ReliefBoundaryPin::index);
        const auto& vertex = mesh.vertices[index];
        Sample result{vertex, mesh.physical[index]};
        if (pin != mesh.boundaryPins.end() && pin->index == index) {
            result.limit = pin->shallowerLimit;
            result.fixed = pin->fixed;
            result.nominalCoast = pin->nominalCoast;
        }
        return result;
    }
    const auto& a = mesh.vertices[edge.first];
    const auto& b = mesh.vertices[edge.last];
    const double fraction = std::clamp((along - edge.lo) / (edge.hi - edge.lo), 0.0, 1.0);
    return {{static_cast<float>(std::lerp(a.x, b.x, fraction)), static_cast<float>(std::lerp(a.y, b.y, fraction)),
             lerpFinite(a.elevation, b.elevation, fraction), lerpFinite(a.nx, b.nx, fraction),
             lerpFinite(a.ny, b.ny, fraction), lerpFinite(a.nz, b.nz, fraction), a.material,
             lerpFinite(classification(a), classification(b), fraction)},
            lerpFinite(mesh.physical[edge.first], mesh.physical[edge.last], fraction)};
}

using NodeKey = std::tuple<std::string_view, std::int64_t, std::int64_t>;

struct Node {
    Sample value;
    std::size_t owner;
    float minimum{-std::numeric_limits<float>::infinity()};
    float fixed{missing};
    bool incompatible{};
    std::vector<std::size_t> tiles{};
};

struct Break {
    double along;
    Side side;
    NodeKey node;
};
using TriangleBreaks = std::array<std::vector<Break>, 3>;

struct TilePlan {
    std::optional<Edges> edges;
    std::map<std::size_t, TriangleBreaks> triangles;
    bool changed{};
};

struct EdgeBreak {
    std::size_t i, j;
    Break a, b;
};
struct SharedPlan {
    SharedSide side;
    std::vector<EdgeBreak> breaks;
};

bool better(const Sample& sample, const ReliefMesh& source, const Sample& existing, const ReliefMesh& owner) {
    const auto rank = [](const Sample& point, const ReliefMesh& mesh) {
        const bool charted = point.vertex.material == ReliefMaterial::land || point.vertex.material == ReliefMaterial::water;
        return std::tuple{!point.fixed, !std::isfinite(point.limit), !point.nominalCoast,
            !charted, !std::isfinite(point.physical),
            mesh.bounds.east - mesh.bounds.west, mesh.origin.x, mesh.origin.y};
    };
    return rank(sample, source) < rank(existing, owner);
}

void elect(Node& node, const Sample& point, std::span<const std::shared_ptr<const ReliefMesh>> meshes,
           std::size_t tile) {
    if (std::ranges::find(node.tiles, tile) == node.tiles.end()) node.tiles.push_back(tile);
    if (point.fixed) {
        if (std::isfinite(node.fixed) && std::abs(node.fixed - point.physical) > observationTolerance) {
            node.incompatible = true;
        }
        node.fixed = point.physical;
    }
    node.minimum = std::max(node.minimum, point.limit);
    if (better(point, *meshes[tile], node.value, *meshes[node.owner])) {
        node.value = point;
        node.owner = tile;
    }
}

bool sameHeight(float a, float b) { return a == b || (std::isnan(a) && std::isnan(b)); }

std::shared_ptr<const ReliefMesh> applyPlan(const std::shared_ptr<const ReliefMesh>& mesh, const TilePlan& plan,
        const std::map<NodeKey, Node>& nodes, std::span<const std::shared_ptr<const ReliefMesh>> meshes,
        const std::shared_ptr<ResourceManager>& resources, std::stop_token stop) {
    if (!plan.changed) return mesh;
    std::size_t extra = 0;
    std::vector<std::string_view> models;
    for (const auto& [triangle, edges] : plan.triangles) {
        for (const auto& edge : edges) {
            extra += edge.size();
            for (const auto& cut : edge) {
                const auto& id = meshes[nodes.at(cut.node).owner]->model;
                if (!id.empty() && id != "none" && id != mesh->model && std::ranges::find(models, id) == models.end()) {
                    models.push_back(id);
                }
            }
        }
    }
    ResourceReservation charge;
    if (resources) {
        auto bytes = sizeof(ReliefMesh) + (mesh->vertices.size() + extra) * (sizeof(ReliefVertex) + sizeof(float)) +
            mesh->offshoreGrid.elevations.size() * sizeof(float) +
            (mesh->indices.size() + extra * 6) * sizeof(std::uint32_t) + mesh->shorelines.size() * sizeof(ReliefVertex) +
            mesh->boundaryPins.size() * sizeof(ReliefBoundaryPin) + mesh->provenance.size() * sizeof(ReliefProvenance);
        for (const auto& model : models) bytes += sizeof(std::string) + model.size();
        auto admitted = resources->tryReserve(ResourceKind::relief, bytes, Priority::visibleRelief);
        if (!admitted) return {};
        charge = std::move(*admitted);
    }
    struct ManagedMesh {
        ManagedMesh(ResourceReservation charge, const ReliefMesh& base) : charge(std::move(charge)), mesh(base) {}
        ~ManagedMesh() { relief_profile::adjust(relief_profile::Gauge::meshBytes, -bytes); }
        ResourceReservation charge;
        ReliefMesh mesh;
        std::int64_t bytes{};
    };
    auto result = std::make_shared<ManagedMesh>(std::move(charge), *mesh);
    auto& output = result->mesh;
    output.offshoreGrid.stitched = output.offshoreGrid.width != 0;
    std::ranges::sort(models);
    output.sharedEdgeModels.assign(models.begin(), models.end());
    output.vertices.reserve(mesh->vertices.size() + extra);
    output.physical.reserve(mesh->physical.size() + extra);
    output.indices.clear();
    output.indices.reserve(mesh->indices.size() + extra * 6);
    const auto add = [&](ReliefVertex vertex, float physical) {
        const auto index = static_cast<std::uint32_t>(output.vertices.size());
        output.vertices.push_back(vertex);
        output.physical.push_back(physical);
        output.minimumElevation = std::min(output.minimumElevation, vertex.elevation);
        output.maximumElevation = std::max(output.maximumElevation, vertex.elevation);
        return index;
    };
    // Modify coincident original vertices in place to keep the faces inside
    // the tile connected; only edge points inside a triangle side are new.
    std::map<std::tuple<std::size_t, std::size_t, NodeKey>, std::uint32_t> edits;
    for (const auto& [triangle, edges] : plan.triangles) {
        for (std::size_t side = 0; side < 3; ++side) {
            const auto start = mesh->indices[triangle + side], end = mesh->indices[triangle + (side + 1) % 3];
            const auto& va = mesh->vertices[start];
            const auto& vb = mesh->vertices[end];
            for (const auto& cut : edges[side]) {
                const auto& point = nodes.at(cut.node).value;
                const bool alongY = vertical(cut.side);
                const auto local = [&](double value, double origin) { return static_cast<float>(value - origin); };
                auto vertex = point.vertex;
                vertex.x = alongY ? va.x : local(cut.along, mesh->origin.x);
                vertex.y = alongY ? local(cut.along, mesh->origin.y) : va.y;
                const auto boundary = mesh->bounds;
                if (!alongY && same(cut.along, boundary.west)) vertex.x = local(boundary.west, mesh->origin.x);
                if (!alongY && same(cut.along, boundary.east)) vertex.x = local(boundary.east, mesh->origin.x);
                if (alongY && same(cut.along, boundary.south)) vertex.y = local(boundary.south, mesh->origin.y);
                if (alongY && same(cut.along, boundary.north)) vertex.y = local(boundary.north, mesh->origin.y);
                // A boundary point shared by land and water has one height
                // and two per-face materials, just like a coastline vertex.
                vertex.material = va.material;
                const double margin = (boundary.east - boundary.west) * std::numeric_limits<float>::epsilon() * 0.55;
                const auto coincides = [&](const ReliefVertex& original) {
                    return std::hypot(vertex.x - original.x, vertex.y - original.y) <= margin;
                };
                const auto touchesStart = coincides(va);
                const auto touchesEnd = coincides(vb);
                if (touchesStart || touchesEnd) {
                    const auto index = touchesStart ? start : end;
                    const auto& original = mesh->vertices[index];
                    vertex.x = original.x;
                    vertex.y = original.y;
                    vertex.material = original.material;
                    output.vertices[index] = vertex;
                    output.physical[index] = point.physical;
                    output.minimumElevation = std::min(output.minimumElevation, vertex.elevation);
                    output.maximumElevation = std::max(output.maximumElevation, vertex.elevation);
                } else {
                    const auto index = add(vertex, point.physical);
                    edits.emplace(std::tuple{triangle, side, cut.node}, index);
                }
            }
        }
        if (stop.stop_requested()) return {};
    }
    const auto unchanged = [&](std::size_t first, std::size_t last) {
        output.indices.insert(output.indices.end(), mesh->indices.begin() + first, mesh->indices.begin() + last);
    };
    std::size_t cursor = 0;
    for (const auto& [triangle, edges] : plan.triangles) {
        if (stop.stop_requested()) return {};
        unchanged(cursor, triangle);
        cursor = triangle + 3;
        std::vector<std::uint32_t> ring;
        for (std::size_t side = 0; side < 3; ++side) {
            const auto start = mesh->indices[triangle + side], end = mesh->indices[triangle + (side + 1) % 3];
            ring.push_back(start);
            std::vector<std::uint32_t> inserted;
            for (const auto& cut : edges[side]) {
                if (const auto found = edits.find({triangle, side, cut.node}); found != edits.end()) {
                    inserted.push_back(found->second);
                }
            }
            if (inserted.empty()) continue;
            const auto& a = output.vertices[start];
            const auto& b = output.vertices[end];
            const auto distance = [&](std::uint32_t index) {
                const auto& v = output.vertices[index];
                return v.x * (b.x - a.x) + v.y * (b.y - a.y);
            };
            std::ranges::sort(inserted, {}, distance);
            const auto duplicate = std::ranges::unique(inserted, [&](auto u, auto v) {
                return output.vertices[u].x == output.vertices[v].x && output.vertices[u].y == output.vertices[v].y;
            });
            ring.insert(ring.end(), inserted.begin(), duplicate.begin());
        }
        if (ring.size() == 3) {
            unchanged(triangle, cursor);
            continue;
        }
        // A triangle can touch two outer sides at a corner. An interior
        // barycentre lets us split both sides without zero-area triangles.
        const auto a = mesh->indices[triangle], b = mesh->indices[triangle + 1], c = mesh->indices[triangle + 2];
        const auto& u = output.vertices[a];
        const auto& v = output.vertices[b];
        const auto& w = output.vertices[c];
        const auto centroid = add({(u.x + v.x + w.x) / 3, (u.y + v.y + w.y) / 3,
            (u.elevation + v.elevation + w.elevation) / 3, (u.nx + v.nx + w.nx) / 3,
            (u.ny + v.ny + w.ny) / 3, (u.nz + v.nz + w.nz) / 3, u.material,
            (classification(u) + classification(v) + classification(w)) / 3},
            output.offshoreGrid.width
                ? static_cast<float>(output.physicalOnTriangle({a, b, c}, {1.0 / 3, 1.0 / 3, 1.0 / 3}))
                : (output.physical[a] + output.physical[b] + output.physical[c]) / 3);
        for (std::size_t i = 0; i < ring.size(); ++i) {
            output.indices.insert(output.indices.end(), {ring[i], ring[(i + 1) % ring.size()], centroid});
        }
    }
    unchanged(cursor, mesh->indices.size());
    result->bytes = static_cast<std::int64_t>(output.vertices.capacity() * sizeof(ReliefVertex) +
        output.offshoreGrid.elevations.capacity() * sizeof(float) +
        output.physical.capacity() * sizeof(float) + output.indices.capacity() * sizeof(std::uint32_t) +
        output.shorelines.capacity() * sizeof(ReliefVertex) + output.boundaryPins.capacity() * sizeof(ReliefBoundaryPin));
    relief_profile::adjust(relief_profile::Gauge::meshBytes, result->bytes);
    return std::shared_ptr<const ReliefMesh>(result, &output);
}

} // namespace

ReliefStitchResult stitchReliefMeshes(std::span<const std::shared_ptr<const ReliefMesh>> meshes,
        std::span<const StitchedRelief> previous, const std::shared_ptr<ResourceManager>& resources,
        std::stop_token stop) {
    const relief_profile::Scope timer(relief_profile::Stage::meshStitch);
    ReliefStitchResult result;
    result.tiles.reserve(meshes.size());
    for (const auto& mesh : meshes) result.tiles.push_back({mesh, {}, mesh});
    const auto sides = sharedSides(meshes);
    const auto issue = [&](const SharedSide& side, ReliefBoundaryStatus status) {
        result.issues.push_back({side.point(side.lo), side.point(side.hi), status, meshes[side.first]->frame,
                                 meshes[side.second]->frame});
    };
    if (sides.empty()) return result;
    ResourceReservation working;
    if (resources) {
        // Boundary profiles, nodes and edit maps stay in this pass. Count
        // actual boundary vertices so fine islands and pins are included.
        std::size_t boundaryVertices = 0;
        for (const auto& mesh : meshes) {
            boundaryVertices += std::ranges::count_if(mesh->vertices, [&](const ReliefVertex& vertex) {
                return boundaryMask(*mesh, vertex) != 0;
            });
        }
        auto charge = resources->tryReserve(ResourceKind::topology, boundaryVertices * 512, Priority::visibleRelief);
        if (!charge) {
            for (const auto& side : sides) issue(side, ReliefBoundaryStatus::resourceLimited);
            return result;
        }
        working = std::move(*charge);
    }
    std::vector<TilePlan> plans(meshes.size());
    std::vector<SharedPlan> joined;
    std::map<NodeKey, Node> nodes;
    for (const auto& side : sides) {
        if (stop.stop_requested()) return {};
        const auto& a = *meshes[side.first];
        const auto& b = *meshes[side.second];
        if (a.frame.empty() || a.frame != b.frame) {
            issue(side, ReliefBoundaryStatus::unrelatedDatums);
            continue;
        }
        if (!plans[side.first].edges) plans[side.first].edges = boundaryEdges(a, stop);
        if (!plans[side.second].edges) plans[side.second].edges = boundaryEdges(b, stop);
        const auto& edgeA = (*plans[side.first].edges)[side.a];
        const auto& edgeB = (*plans[side.second].edges)[side.b];
        auto& plan = joined.emplace_back(SharedPlan{side, {}});
        const double tolerance = std::max(a.bounds.east - a.bounds.west, b.bounds.east - b.bounds.west) *
                                 std::numeric_limits<float>::epsilon() * 0.55;
        double covered = side.lo;
        bool missingSurface = false;
        for (std::size_t i = 0, j = 0; i < edgeA.size() && j < edgeB.size();) {
            const auto& x = edgeA[i];
            const auto& y = edgeB[j];
            const auto lo = std::max({x.lo, y.lo + side.offset, side.lo});
            const auto hi = std::min({x.hi, y.hi + side.offset, side.hi});
            if (hi > lo + tolerance) {
                missingSurface |= lo > covered + tolerance;
                covered = std::max(covered, hi);
                for (const auto along : {lo, hi}) {
                    const auto point = side.point(along);
                    double longitude = std::remainder(point.x, worldWidth);
                    if (same(longitude, worldWidth * 0.5)) longitude = -worldWidth * 0.5;
                    const NodeKey key{a.frame, std::llround(longitude * 100'000), std::llround(point.y * 100'000)};
                    const auto sampleA = sample(a, x, along, tolerance);
                    const auto sampleB = sample(b, y, along - side.offset, tolerance);
                    auto& node = nodes.try_emplace(key, Node{sampleA, side.first}).first->second;
                    elect(node, sampleA, meshes, side.first);
                    elect(node, sampleB, meshes, side.second);
                    plan.breaks.push_back({i, j, {along, side.a, key}, {along - side.offset, side.b, key}});
                }
            }
            if (x.hi < y.hi + side.offset - tolerance) ++i;
            else if (x.hi > y.hi + side.offset + tolerance) ++j;
            else {
                ++i;
                ++j;
            }
        }
        if (missingSurface || side.hi > covered + tolerance) issue(side, ReliefBoundaryStatus::missingSurface);
    }
    for (auto& [key, node] : nodes) {
        if (std::isfinite(node.minimum)) {
            node.incompatible |= std::isfinite(node.fixed) && node.minimum > node.fixed + observationTolerance;
            node.value.physical = std::isfinite(node.value.physical) ? std::max(node.value.physical, node.minimum)
                                                                    : node.minimum;
            node.value.vertex.elevation = std::max(node.value.vertex.elevation, node.minimum);
        }
    }
    std::vector<std::vector<std::size_t>> dependencies(meshes.size());
    for (const auto& plan : joined) {
        const auto side = plan.side;
        if (std::ranges::any_of(plan.breaks, [&](const auto& cut) { return nodes.at(cut.a.node).incompatible; })) {
            issue(side, ReliefBoundaryStatus::conflictingObservations);
            continue;
        }
        if (plan.breaks.empty()) continue;
        const auto apply = [&](std::size_t tile, Side edge, std::size_t segment, const Break& cut) {
            auto& plan = plans[tile];
            const auto& intervals = (*plan.edges)[edge];
            const auto& line = intervals[segment];
            auto& breaks = plan.triangles[line.triangle][line.edge];
            if (std::ranges::any_of(breaks, [&](const auto& item) { return item.node == cut.node; })) return;
            breaks.push_back(cut);
            const auto& mesh = *meshes[tile];
            const double tolerance = (mesh.bounds.east - mesh.bounds.west) *
                                     std::numeric_limits<float>::epsilon() * 0.55;
            const auto native = sample(mesh, line, cut.along, tolerance);
            const auto& node = nodes.at(cut.node);
            const auto& chosen = node.value;
            // A diagonal neighbor can contribute to a corner shared by
            // several pairs. Its identity is part of each dependent mesh.
            for (const auto peer : node.tiles) {
                if (peer != tile && std::ranges::find(dependencies[tile], peer) == dependencies[tile].end()) {
                    dependencies[tile].push_back(peer);
                }
            }
            plan.changed |= (cut.along > line.lo + tolerance && cut.along < line.hi - tolerance) ||
                !sameHeight(native.physical, chosen.physical) ||
                classification(native.vertex) != classification(chosen.vertex) ||
                native.vertex.elevation != chosen.vertex.elevation || native.vertex.nx != chosen.vertex.nx ||
                native.vertex.ny != chosen.vertex.ny || native.vertex.nz != chosen.vertex.nz;
        };
        for (const auto& cut : plan.breaks) {
            apply(side.first, side.a, cut.i, cut.a);
            apply(side.second, side.b, cut.j, cut.b);
        }
    }
    for (std::size_t i = 0; i < meshes.size(); ++i) {
        if (stop.stop_requested()) return {};
        auto& tile = result.tiles[i];
        std::ranges::sort(dependencies[i]);
        for (const auto peer : dependencies[i]) tile.neighbors.push_back(meshes[peer]);
        const auto found = std::ranges::find_if(previous, [&](const auto& old) {
            return old.base.lock() == meshes[i] && std::ranges::equal(old.neighbors, tile.neighbors,
                [](const auto& a, const auto& b) { return a.lock() == b.lock(); });
        });
        tile.mesh = found == previous.end() ? applyPlan(meshes[i], plans[i], nodes, meshes, resources, stop) : found->mesh;
        if (!tile.mesh && !stop.stop_requested()) {
            // Do not publish a half-stitched pair. Keep the original local
            // terrain until both sides can be committed together.
            for (std::size_t j = 0; j < meshes.size(); ++j) result.tiles[j].mesh = meshes[j];
            for (auto& current : result.tiles) current.neighbors.clear();
            for (const auto& side : sides) issue(side, ReliefBoundaryStatus::resourceLimited);
            break;
        }
    }
    return stop.stop_requested() ? ReliefStitchResult{} : std::move(result);
}

} // namespace chart
