/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "terrain/height_tile.hpp"
#include "terrain/lake_outlines.hpp"

#include <filesystem>
#include <span>
#include <stop_token>

namespace chart {

class ResourceManager;
class ChartDepth;

// A view of the already triangulated background areas in chart paint order.
// Layer visibility controls portrayal, not the geographic evidence used here.
// Keep the owners alive for worker reads, including during chart replacement.
class ChartSurface {
public:
    using Owner = std::shared_ptr<const Chart>;
    using Surface = SymbolAtlas::Surface;
    static constexpr int firstZoom = 9;
    static constexpr int depthZoom = 18;

    ChartSurface() = default;
    explicit ChartSurface(std::span<const Owner> charts, const std::shared_ptr<ResourceManager>& resources = {},
                          const ChartSurface* previous = nullptr);

    [[nodiscard]] int detailZoom(TerrainTileId id) const {
        const auto area = footprint(id);
        int zoom = 0;
        for (const auto& cell : cells_) {
            if (!cell.bounds.intersects(localArea(area, cell.bounds))) continue;
            // Projected spacing of 38 m for water masks and 4.8 m for harbour depths.
            if (cell.depth || !cell.depthIndex.empty()) return depthZoom;
            zoom = 15;
        }
        return zoom;
    }

    // The active generation owns its pack lease, even with just the global DEM.
    [[nodiscard]] std::filesystem::path depthIndex(TerrainTileId id) const;

    [[nodiscard]] bool intersects(TerrainTileId id) const { return detailZoom(id) != 0; }

    // Invalidate only tiles whose ordered contributors may have changed.
    [[nodiscard]] bool differs(const ChartSurface& other, TerrainTileId id) const {
        if (id.zoom < firstZoom) return false;
        const auto area = footprint(id);
        auto next = [&](auto& it, auto end) -> const Chart* {
            while (it != end) {
                const auto& cell = *it++;
                if (cell.bounds.intersects(localArea(area, cell.bounds))) return cell.owner.get();
            }
            return nullptr;
        };
        auto a = cells_.begin();
        auto b = other.cells_.begin();
        for (;;) {
            const auto* current = next(a, cells_.end());
            if (current != next(b, other.cells_.end())) return true;
            if (!current) return false;
        }
    }

    [[nodiscard]] std::shared_ptr<const HeightTile> apply(std::shared_ptr<const HeightTile> tile,
                                                          std::stop_token stop = {}, bool includeDepths = true,
                                                          LakeConstraints* constraints = nullptr,
                                                          const std::filesystem::path& indexedPack = {}) const {
        if (!tile || tile->id.zoom < firstZoom || cells_.empty()) return tile;
        const bool depths = includeDepths && tile->id.zoom >= 12 && detailZoom(tile->id) == depthZoom;
        if (!depths && std::ranges::none_of(tile->elevations, [](auto z) { return z > 0; })) return tile;
        const auto area = footprint(tile->id);
        const auto step = (area.east - area.west) / (HeightTile::side - 1);
        Mask mask{};
        for (const auto& cell : cells_) {
            const auto local = localArea(area, cell.bounds);
            if (!cell.bounds.intersects(local)) continue;
            for (const auto& batch : cell.owner->tiles) {
                if (stop.stop_requested()) return {};
                if (batch.layer != ChartLayer::areas || !batch.bounds.intersects(local)) continue;
                const Point origin{batch.origin.x - local.west, local.north - batch.origin.y};
                for (const auto& range : batch.reliefRanges) {
                    if (range.kind != ReliefKind::area) continue;
                    const std::size_t end = std::size_t{range.firstVertex} + range.vertexCount;
                    if (end > batch.vertices.size()) continue;
                    for (std::size_t i = range.firstVertex; i + 2 < end; i += 3) {
                        if (i % 768 == 0 && stop.stop_requested()) return {};
                        const auto vertices = batch.vertices.triangle(i);
                        const auto token = vertices[0].rgba;
                        if ((token & 65535U) != (paletteToken(0) & 65535U) ||
                            token != vertices[1].rgba || token != vertices[2].rgba) continue;
                        const auto surface = cell.owner->atlas->surfaces[(token >> 16) & 255U];
                        if (surface == Surface::unknown) continue;
                        auto point = [&](const Vertex& v) {
                            return Point{(origin.x + v.x) / step, (origin.y - v.y) / step};
                        };
                        // Overview mainland can include uncharted inland
                        // lakes. Preserve explicit drying at every scale.
                        const auto band = cell.owner->usageBand;
                        const bool overview = band == 1 || band == 2;
                        const bool block = surface == Surface::drying ||
                            (surface == Surface::land && !overview && tile->id.zoom >= 12);
                        paint(mask, surface, point(vertices[0]), point(vertices[1]), point(vertices[2]),
                              constraints, block ? LakeConstraint::blocked : LakeConstraint::none);
                    }
                }
            }
        }
        // Inland water can be well above sea level. A land or drying polygon
        // cancels coarser water evidence. Leave observed depths, drying
        // samples and the persistent DEM unchanged by this classification.
        std::shared_ptr<HeightTile> result;
        for (std::size_t i = 0; i < mask.size(); ++i) {
            if (mask[i] != Surface::water || tile->elevations[i] <= 0 ||
                tile->classification[i] == TerrainSurface::water ||
                tile->classification[i] == TerrainSurface::drying) continue;
            if (!result) result = std::make_shared<HeightTile>(*tile);
            result->classification[i] = TerrainSurface::water;
        }
        if (depths) {
            applyDepths(*tile, area, mask, result, stop, indexedPack);
            if (stop.stop_requested()) return {};
        }
        if (result) return result;
        return tile;
    }

private:
    struct Cell {
        Owner owner;
        Bounds bounds;
        std::shared_ptr<ChartDepth> depth;
        std::filesystem::path depthIndex;
    };
    std::vector<Cell> cells_;
    using Mask = std::array<Surface, HeightTile::side * HeightTile::side>;

    void applyDepths(const HeightTile& tile, Bounds area, const Mask& mask,
                     std::shared_ptr<HeightTile>& result, std::stop_token stop,
                     const std::filesystem::path& indexedPack) const;

    static Bounds footprint(TerrainTileId id) {
        const auto nw = terrainTileSample(id, -HeightTile::halo, -HeightTile::halo);
        constexpr int last = HeightTile::intervals + HeightTile::halo;
        const auto se = terrainTileSample(id, last, last);
        return {nw.x, se.y, se.x, nw.y};
    }

    static Bounds localArea(Bounds area, Bounds cell) {
        const auto shift = worldWidth * std::round((cell.center().x - area.center().x) / worldWidth);
        return {area.west + shift, area.south, area.east + shift, area.north};
    }

    // Rasterize at the actual CDLOD knots, including the one-sample halo.
    // Both windings occur in cached charts. Clip before integer conversion.
    static void paint(Mask& mask, Surface surface, Point a, Point b, Point c,
                      LakeConstraints* constraints, LakeConstraint value) {
        constexpr double last = HeightTile::side - 1;
        const auto left = std::max(0.0, std::min({a.x, b.x, c.x}));
        const auto right = std::min(last, std::max({a.x, b.x, c.x}));
        const auto top = std::max(0.0, std::min({a.y, b.y, c.y}));
        const auto bottom = std::min(last, std::max({a.y, b.y, c.y}));
        if (left > right || top > bottom) return;
        const auto edge = [](Point p, Point q, double x, double y) {
            return (q.x - p.x) * (y - p.y) - (q.y - p.y) * (x - p.x);
        };
        const auto winding = edge(a, b, c.x, c.y);
        if (!std::isfinite(winding) || winding == 0) return;
        if (winding < 0) std::swap(b, c);
        for (int y = static_cast<int>(std::ceil(top)); y <= bottom; ++y) {
            for (int x = static_cast<int>(std::ceil(left)); x <= right; ++x) {
                if (edge(a, b, x, y) >= 0 && edge(b, c, x, y) >= 0 && edge(c, a, x, y) >= 0) {
                    const auto index = y * HeightTile::side + x;
                    mask[index] = surface;
                    if (constraints) (*constraints)[index] = value;
                }
            }
        }
    }
};

} // namespace chart
