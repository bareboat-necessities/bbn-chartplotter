/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

namespace chart {

float render_detail::paletteLight(ChartPalette palette) {
    switch (palette) {
    case ChartPalette::night: return 0.18F;
    case ChartPalette::dusk: return 0.45F;
    case ChartPalette::day: return 1.0F;
    }
    return 1.0F;
}

namespace {

std::array<float, 3> reliefSunDirection(const ReliefStyle& style) {
    constexpr float radians = std::numbers::pi_v<float> / 180.0F;
    const float azimuth = style.lightAzimuth * radians;
    const float altitude = style.lightElevation * radians;
    const float horizontal = std::cos(altitude);
    return {std::sin(azimuth) * horizontal, std::cos(azimuth) * horizontal, std::sin(altitude)};
}

TerrainTileId terrainChild(TerrainTileId id, int quadrant) {
    return {id.zoom + 1, id.x * 2 + quadrant % 2, id.y * 2 + quadrant / 2};
}

TerrainTileId terrainRegion(const TerrainDraw& draw) {
    return draw.quadrant == wholeTerrainTile ? draw.id : terrainChild(draw.id, draw.quadrant);
}

bool terrainIntersectsViewport(TerrainTileId id, Bounds viewport) {
    auto bounds = terrainTileBounds(id);
    const auto shift = std::round((viewport.center().x - bounds.center().x) / worldWidth) * worldWidth;
    bounds.west += shift;
    bounds.east += shift;
    return bounds.intersects(viewport);
}

bool terrainUsesParentGrid(const TerrainDraw& draw, TerrainLodCamera eye) {
    if (draw.id.zoom == 0 || draw.sourceContributes || draw.startupBlend || draw.pinnedCorners != 0) return false;
    bool admissionUsesParent = draw.admissionMorph == 1.0F &&
        draw.cornerAdmissions == std::numeric_limits<std::uint32_t>::max();
    for (unsigned side = 0; side < 4; ++side) {
        const auto mode = static_cast<TerrainEdge>((draw.edgeModes >> (2 * side)) & 3U);
        if (mode == TerrainEdge::pin) return false;
        admissionUsesParent &= mode == TerrainEdge::collapse || ((draw.edgeAdmissions >> (8 * side)) & 255U) == 255U;
    }
    // Leave a margin for the single-precision shader's lattice and distance
    // arithmetic. Every knot must have reached the same parent surface.
    constexpr double distanceGuard = 1.0001;
    return admissionUsesParent || terrainLodDistance(eye, terrainTileBounds(terrainRegion(draw))) >=
        distanceGuard * terrainLodEnd(draw.id.zoom);
}

bool sameTerrainSurface(const HeightTile& a, const HeightTile& b) {
    return a.elevations == b.elevations && a.residualCentimetres == b.residualCentimetres &&
           a.classification == b.classification && a.shoreDistances == b.shoreDistances &&
           a.shorePlanes == b.shorePlanes;
}

// Compare the canonical overlap, including one sample on either side of
// the boundary for symmetric finite differences on both adjacent draws.
bool terrainBoundaryMatches(const HeightTile& tile, const HeightTile& next, int dx, int dy, bool sameTile = false) {
    constexpr int end = HeightTile::intervals;
    constexpr int halo = HeightTile::halo;
    const int x0 = dx > 0 ? end - halo : -halo;
    const int x1 = dx < 0 ? halo : end + halo;
    const int y0 = dy > 0 ? end - halo : -halo;
    const int y1 = dy < 0 ? halo : end + halo;
    const int shiftX = sameTile ? 0 : dx * end;
    const int shiftY = sameTile ? 0 : dy * end;
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            const auto a = HeightTile::sampleIndex(x, y);
            const auto b = HeightTile::sampleIndex(x - shiftX, y - shiftY);
            if (tile.displayElevation(a) != next.displayElevation(b) || tile.classification[a] != next.classification[b] ||
                tile.shoreDistance(a) != next.shoreDistance(b) || tile.shorePlane(a) != next.shorePlane(b)) {
                return false;
            }
        }
    }
    return true;
}

bool completeTerrainTile(const HeightTile& tile) {
    for (int row = 0; row <= HeightTile::intervals; ++row) {
        const auto line = std::span(tile.elevations).subspan(HeightTile::sampleIndex(0, row), HeightTile::intervals + 1);
        if (std::ranges::find(line, HeightTile::noData) != line.end()) return false;
    }
    return true;
}

bool visuallyEquivalentTerrain(const HeightTile& tile, const HeightTile& parent, Bounds viewport,
                               const ReliefProjection& projection, double metresPerPixel) {
    constexpr int last = HeightTile::intervals;
    const auto bounds = terrainTileBounds(tile.id);
    const auto step = (bounds.east - bounds.west) / last;
    const auto shift = std::round((viewport.center().x - bounds.center().x) / worldWidth) * worldWidth;
    const Bounds shifted{bounds.west + shift, bounds.south, bounds.east + shift, bounds.north};
    if (!shifted.intersects(viewport)) return true;
    const auto knot = [](double offset) {
        return static_cast<int>(std::clamp(offset, 0.0, static_cast<double>(last)));
    };
    const auto x0 = knot(std::floor((viewport.west - shifted.west) / step));
    const auto x1 = knot(std::ceil((viewport.east - shifted.west) / step));
    const auto y0 = knot(std::floor((shifted.north - viewport.north) / step));
    const auto y1 = knot(std::ceil((shifted.north - viewport.south) / step));
    // Bound displacement in the visible projection and slope changes at the
    // finer grid spacing. A change in classification always keeps its morph.
    const auto tolerance = std::min(0.25 * metresPerPixel / std::max(0.3, std::abs(projection.sine)), 0.01 * step);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            if (terrainProjectedKnotError(tile, parent, x, y, shifted.north, step, projection) > tolerance) return false;
        }
    }
    return true;
}

constexpr std::array<std::array<int, 2>, 4> terrainCornerSides{{{0, 3}, {0, 1}, {1, 2}, {2, 3}}};
constexpr std::array<std::array<int, 2>, 4> terrainCornerAxes{{{0, 1}, {2, 1}, {2, 3}, {0, 3}}};

std::pair<int, int> terrainCornerKey(const TerrainDraw& draw, std::size_t corner) {
    constexpr int intervals = HeightTile::intervals;
    constexpr int worldColumns = (1 << maximumTerrainZoom) * intervals;
    const auto grid = terrainGridBounds(draw.quadrant);
    const int x = draw.id.x * intervals + grid[terrainCornerAxes[corner][0]];
    const int y = draw.id.y * intervals + grid[terrainCornerAxes[corner][1]];
    const auto shift = maximumTerrainZoom - draw.id.zoom;
    return {(x << shift) % worldColumns, y << shift};
}

} // namespace

void Renderer::Impl::setTerrainTiles(std::vector<std::shared_ptr<const HeightTile>> tiles, std::optional<bool> hierarchyPending) {
    terrainHierarchyPending_ = hierarchyPending;
    decltype(wantedTerrain_) requested;
    for (auto& tile : tiles) {
        if (tile && validTerrainTileId(tile->id) && completeTerrainTile(*tile)) {
            const auto id = tile->id;
            requested.insert_or_assign(id, std::move(tile));
        }
    }
    if (requested == wantedTerrain_) return;
    if (wantedTerrain_.empty() != requested.empty()) selectedView_.reset();
    wantedTerrain_ = std::move(requested);
    terrainCoverageDirty_ = true;
}

void Renderer::Impl::retireTerrainTexture(std::unique_ptr<Texture> texture) {
    if (texture->lastUse > completedSerial_) retiredTextures_.push_back(std::move(texture));
}

bool Renderer::Impl::reclaimTerrain(TerrainReclaim scope) {
    auto oldest = terrain_.end();
    for (auto item = terrain_.begin(); item != terrain_.end(); ++item) {
        if ((item->first.zoom == 0 && scope != TerrainReclaim::fallback) ||
            (scope == TerrainReclaim::inactive &&
             (wantedTerrain_.contains(item->first) || terrainStartupTiles_.contains(item->first))) ||
            item->second.texture->lastUse > completedSerial_) continue;
        // The map visits the root first. Reclaim finer tiles before removing
        // the last available terrain surface to make room for a chart.
        if (oldest == terrain_.end() || oldest->first.zoom == 0 ||
            item->second.texture->lastUse < oldest->second.texture->lastUse) oldest = item;
    }
    if (oldest == terrain_.end()) {
        if (scope != TerrainReclaim::fallback || !terrain_.empty() || !terrainIndices_.buffer ||
            terrainIndicesLastUse_ > completedSerial_) {
            return false;
        }
        terrainIndices_.reset();
        terrainIndicesLastUse_ = 0;
        return true;
    }
    if (oldest->second.previous) retireTerrainTexture(std::move(oldest->second.previous->texture));
    terrain_.erase(oldest);
    terrainCoverageDirty_ = true;
    if (options_.resources) options_.resources->recordEvictions(1);
    return true;
}

std::optional<std::uint64_t> Renderer::Impl::pendingTerrainFence() const {
    std::optional<std::uint64_t> pending;
    if (terrainIndicesLastUse_ > completedSerial_) pending = terrainIndicesLastUse_;
    const auto observe = [&](const Texture& texture) {
        if (texture.lastUse > completedSerial_) pending = std::min(pending.value_or(texture.lastUse), texture.lastUse);
    };
    for (const auto& [id, geometry] : terrain_) {
        observe(*geometry.texture);
        if (geometry.previous) observe(*geometry.previous->texture);
    }
    return pending;
}

void Renderer::Impl::buildTerrainCoverage(View view, int height, Bounds viewport, Clock::time_point now) {
    const terrain_trace::Scope admission("terrain_admission_selection");
    terrainCoverageDirty_ = false;
    terrainCoverageViewport_ = viewport;
    std::set<TerrainTileId> blocked;
    using Coverage = std::map<TerrainTileId, std::size_t>;
    const ReliefProjection projection(view, height);
    const bool blending = terrainStartup_ == TerrainStartup::blending && terrainStartupPhase_ != 0;
    const bool coarseOnly = terrainStartup_ == TerrainStartup::staging ||
        (terrainStartup_ == TerrainStartup::blending && !blending);
    const auto wanted = [&](TerrainTileId id) {
        if (blending) return terrainStartupTiles_.contains(id);
        return !coarseOnly && wantedTerrain_.contains(id);
    };

    // A draw region can use a whole tile or one of its quadrants. The region
    // index records both spatial coverage and the resolution of the actual grid.
    const auto assemble = [&](auto&& traverse, TerrainTileId id, Coverage& levels) -> void {
        const auto found = terrain_.find(id);
        if (found == terrain_.end() || blocked.contains(id) || (id.zoom && !wanted(id))) return;
        auto& geometry = found->second;
        auto* parent = id.zoom ? &terrain_.at(terrainParent(id)) : &geometry;
        const auto add = [&](int quadrant) {
            const TerrainDraw draw{id, &geometry, parent, quadrant};
            levels.emplace(terrainRegion(draw), terrainCoverage_.size());
            terrainCoverage_.push_back(draw);
        };
        std::array<bool, 4> children{};
        if (id.zoom < maximumTerrainZoom) {
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                const auto child = terrainChild(id, quadrant);
                children[quadrant] = wanted(child) && terrain_.contains(child) && !blocked.contains(child);
            }
        }
        // Skip an intermediate animation if a prepared child can use it
        // and the finer surface is already equivalent inside this viewport.
        // A visibly changed intermediate still admits against its parent.
        const bool preparedChild = std::ranges::any_of(children, std::identity{});
        if (!blending && id.zoom && preparedChild && !geometry.previous && !parent->previous &&
            (!geometry.exposed || now - *geometry.exposed < terrainRefinementDuration)) {
            const auto source = geometry.source.lock();
            const auto coarse = parent->source.lock();
            const auto drawableMetresPerPixel = view.metersPerPixel * height / chartArea_.extent.height;
            if (source && coarse && visuallyEquivalentTerrain(*source, *coarse, viewport, projection,
                                                               drawableMetresPerPixel)) {
                geometry.exposed = now - terrainRefinementDuration;
                terrain_trace::instant("tile_admission_equivalent", id, static_cast<std::int64_t>(serial_));
            }
        }
        const bool exposed = blending || !id.zoom || (geometry.exposed && now - *geometry.exposed >= terrainRefinementDuration);
        if (!preparedChild || !exposed) {
            add(wholeTerrainTile);
            return;
        }
        for (int quadrant = 0; quadrant < 4; ++quadrant) {
            if (children[quadrant]) traverse(traverse, terrainChild(id, quadrant), levels);
            else add(quadrant);
        }
    };
    const auto visitNeighbors = [](const Coverage& levels, TerrainTileId region, std::size_t side, auto action) {
        constexpr std::array offsets{std::array{0, -1}, std::array{1, 0}, std::array{0, 1}, std::array{-1, 0}};
        constexpr std::array boundaryChildren{std::array{2, 3}, std::array{0, 2}, std::array{0, 1}, std::array{1, 3}};
        const int count = 1 << region.zoom;
        region.x = (region.x + offsets[side][0] + count) % count;
        region.y += offsets[side][1];
        if (region.y < 0 || region.y >= count) return;
        for (auto ancestor = region; ancestor.zoom >= 0; ancestor = terrainParent(ancestor)) {
            if (const auto hit = levels.find(ancestor); hit != levels.end()) {
                action(hit->second);
                return;
            }
        }
        // An adjacent region can contain both finer children and unrefined
        // quadrants. Visit only the descendants along our shared edge.
        const auto descend = [&](auto&& visit, TerrainTileId id) -> void {
            if (const auto hit = levels.find(id); hit != levels.end()) {
                action(hit->second);
            } else if (id.zoom < maximumTerrainZoom) {
                for (int quadrant : boundaryChildren[side]) visit(visit, terrainChild(id, quadrant));
            }
        };
        descend(descend, region);
    };
    const auto edgeMayAppear = [&](TerrainTileId region, std::size_t side) {
        auto edge = terrainTileBounds(region);
        switch (side) {
        case 0: edge.south = edge.north; break;
        case 1: edge.west = edge.east; break;
        case 2: edge.north = edge.south; break;
        default: edge.east = edge.west; break;
        }
        const auto shift = std::round((viewport.center().x - edge.center().x) / worldWidth) * worldWidth;
        edge.west += shift;
        edge.east += shift;
        return edge.intersects(viewport);
    };
    const auto compatible = [](const TerrainDraw& draw, const TerrainDraw& other, std::size_t side) {
        // Fine boundary vertices collapse to their parent's lattice. If
        // either source generation disagrees on that shared strip, retain
        // the coarser cut until the ordinary admission can coordinate it.
        if (draw.id.zoom < other.id.zoom || draw.id.zoom > other.id.zoom + 1) return true;
        const auto lhs = draw.id.zoom == other.id.zoom ? draw.geometry->source.lock() : draw.parent->source.lock();
        const auto rhs = other.geometry->source.lock();
        if (!lhs || !rhs) return false;
        if (lhs->id == rhs->id) return true;
        constexpr std::array offsets{std::array{0, -1}, std::array{1, 0}, std::array{0, 1}, std::array{-1, 0}};
        const auto [dx, dy] = offsets[side];
        const int columns = 1 << lhs->id.zoom;
        if (rhs->id.x != (lhs->id.x + dx + columns) % columns || rhs->id.y != lhs->id.y + dy) return false;
        return terrainBoundaryMatches(*lhs, *rhs, dx, dy);
    };

    Coverage levels;
    for (;;) {
        terrainCoverage_.clear();
        levels.clear();
        assemble(assemble, {}, levels);
        bool balanced = true;
        for (const auto& draw : terrainCoverage_) {
            const auto region = terrainRegion(draw);
            for (std::size_t side = 0; side < 4; ++side) {
                if (!edgeMayAppear(region, side)) continue;
                visitNeighbors(levels, region, side, [&](std::size_t adjacent) {
                    const auto& other = terrainCoverage_[adjacent];
                    const int neighbor = other.id.zoom;
                    if (blending && draw.id.zoom > 0 && !compatible(draw, other, side)) {
                        if (blocked.insert(draw.id).second) balanced = false;
                        if (draw.id.zoom == neighbor && blocked.insert(other.id).second) balanced = false;
                    }
                    if (draw.id.zoom <= neighbor + 1) return;
                    // Hold deeper leaves until a visible coarse neighbor
                    // can refine. Offscreen edges cannot constrain the view.
                    auto child = draw.id;
                    while (child.zoom > neighbor + 2) child = terrainParent(child);
                    if (blocked.insert(child).second) balanced = false;
                });
            }
        }
        std::map<std::pair<int, int>, int> cornerLods;
        for (const auto& draw : terrainCoverage_) {
            for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                const auto [item, inserted] = cornerLods.try_emplace(terrainCornerKey(draw, corner), draw.id.zoom);
                if (!inserted) item->second = std::min(item->second, draw.id.zoom);
            }
        }
        for (const auto& draw : terrainCoverage_) {
            const auto grid = terrainGridBounds(draw.quadrant);
            for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                const int coarsest = cornerLods.at(terrainCornerKey(draw, corner));
                if (draw.id.zoom <= coarsest + 1) continue;
                const auto& axes = terrainCornerAxes[corner];
                auto position = terrainTileSample(draw.id, grid[axes[0]], grid[axes[1]]);
                position.x += std::round((viewport.center().x - position.x) / worldWidth) * worldWidth;
                if (!viewport.intersects({position.x, position.y, position.x, position.y})) continue;
                // Diagonally adjacent regions also need a common coarse
                // sample. Hold the deeper branch by the same 2:1 rule.
                auto child = draw.id;
                while (child.zoom > coarsest + 2) child = terrainParent(child);
                if (blocked.insert(child).second) balanced = false;
            }
        }
        if (balanced) break;
    }

    // Link equal-resolution edges so their admission replaces old coverage
    // at the same rate. A pinned segment also pins equal-resolution edges
    // that overlap it. Mixed resolutions use the actual coarse lattice.
    const terrain_trace::Scope topology("terrain_neighbor_topology");
    const std::size_t edgeCount = 4 * terrainCoverage_.size();
    std::vector<std::size_t> groups(edgeCount);
    std::iota(groups.begin(), groups.end(), 0);
    std::vector<TerrainEdge> modes(edgeCount);
    const auto group = [&](std::size_t edge) {
        while (groups[edge] != edge) {
            groups[edge] = groups[groups[edge]];
            edge = groups[edge];
        }
        return edge;
    };
    for (std::size_t i = 0; i < terrainCoverage_.size(); ++i) {
        auto& draw = terrainCoverage_[i];
        const auto region = terrainRegion(draw);
        const auto grid = terrainGridBounds(draw.quadrant);
        for (std::size_t side = 0; side < 4; ++side) {
            const auto edge = 4 * i + side;
            visitNeighbors(levels, region, side, [&](std::size_t adjacent) {
                const auto neighboringLevel = terrainCoverage_[adjacent].id.zoom;
                if (draw.id.zoom == neighboringLevel) {
                    groups[group(edge)] = group(4 * adjacent + (side + 2) % 4);
                    const auto& neighbor = terrainCoverage_[adjacent];
                    const auto neighborGrid = terrainGridBounds(neighbor.quadrant);
                    // A corner can meet the middle of an uninterrupted
                    // same-resolution edge. Lock it to that edge's phase.
                    const auto axis = side % 2;
                    const int offset = (axis == 0 ? draw.id.x : draw.id.y) * HeightTile::intervals;
                    const int nearby = (axis == 0 ? neighbor.id.x : neighbor.id.y) * HeightTile::intervals;
                    for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
                        const auto& sides = terrainCornerSides[corner];
                        if (sides[0] != static_cast<int>(side) && sides[1] != static_cast<int>(side)) continue;
                        const auto along = offset + grid[terrainCornerAxes[corner][axis]];
                        if (along > nearby + neighborGrid[axis] && along < nearby + neighborGrid[axis + 2]) {
                            draw.cornerLocks[corner] = static_cast<int>(side);
                        }
                    }
                } else if (draw.id.zoom == neighboringLevel + 1) {
                    modes[edge] = TerrainEdge::collapse;
                } else if (draw.id.zoom + 1 == neighboringLevel) {
                    modes[edge] = TerrainEdge::pin;
                }
            });
        }
    }
    for (std::size_t edge = 0; edge < edgeCount; ++edge) {
        auto& shared = modes[group(edge)];
        shared = std::max(shared, modes[edge]);
    }
    for (std::size_t i = 0; i < terrainCoverage_.size(); ++i) {
        auto& draw = terrainCoverage_[i];
        for (std::size_t side = 0; side < 4; ++side) {
            const auto edge = group(4 * i + side);
            draw.edgeGroups[side] = edge;
            draw.edgeModes |= static_cast<std::uint32_t>(modes[edge]) << (2 * side);
        }
    }
    std::map<std::pair<int, int>, std::size_t> corners;
    for (auto& draw : terrainCoverage_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            draw.cornerGroups[corner] = corners.try_emplace(terrainCornerKey(draw, corner), corners.size()).first->second;
        }
    }
    terrainCornerGroupCount_ = corners.size();
}

bool Renderer::Impl::terrainHierarchyMayAdvance() const {
    return terrainStartup_ == TerrainStartup::staging && terrainStartupTime_ &&
        ((!terrainHierarchyPending_.value_or(false) && !terrainUploadPending_) ||
         Clock::now() - *terrainStartupTime_ >= terrainStartupStagingDuration);
}

void Renderer::Impl::finishTerrainStartup(Clock::time_point now) {
    for (const auto id : terrainStartupPresented_) {
        const auto resident = terrain_.find(id);
        if (resident != terrain_.end()) resident->second.exposed = now - terrainRefinementDuration;
    }
    terrainStartupPresented_.clear();
    terrainStartupTiles_.clear();
    terrainStartupTime_.reset();
    terrainStartup_ = TerrainStartup::complete;
    terrainCoverageDirty_ = true;
}

void Renderer::Impl::advanceTerrainStartup(Clock::time_point now, Bounds viewport, bool canAdmitLateHierarchy) {
    if (terrainStartup_ == TerrainStartup::awaitingRoot && terrain_.contains(TerrainTileId{})) {
        const bool hasHierarchy = terrainHierarchyPending_ && wantedTerrain_.rbegin()->first.zoom >= 2;
        terrainStartup_ = terrainHierarchyPending_.value_or(false) || hasHierarchy ?
            TerrainStartup::staging : TerrainStartup::complete;
    }
    if (!terrain_.contains(TerrainTileId{})) return;

    // A new batch may arrive after staging timed out, or after navigation
    // returned to a coarse-only cut. Reuse the coordinated transition when
    // the last presentation had no other surface to preserve and a visible
    // child and grandchild are both ready to replace the root.
    const bool late = terrainStartup_ == TerrainStartup::complete && canAdmitLateHierarchy &&
        presentedTerrainRootOnly_ && std::ranges::any_of(terrain_, [&](const auto& item) {
            const auto id = item.first;
            if (id.zoom != 2 || !wantedTerrain_.contains(id)) return false;
            const auto parent = terrainParent(id);
            return wantedTerrain_.contains(parent) && terrain_.contains(parent) && terrainIntersectsViewport(id, viewport);
        });
    if (!late && !terrainHierarchyMayAdvance()) return;

    // Freeze the prepared cut for this short transition. Later arrivals
    // remain queued while the cut morphs from the already presented root.
    int deepest = 0;
    for (const auto& [id, geometry] : terrain_) {
        if (wantedTerrain_.contains(id)) {
            if (auto source = geometry.source.lock()) terrainStartupTiles_.try_emplace(id, std::move(source));
            deepest = std::max(deepest, id.zoom);
        }
    }
    if (deepest < 2) {
        finishTerrainStartup(now);
    } else {
        terrainStartup_ = TerrainStartup::blending;
        terrainStartupTime_ = now;
        terrainStartupPhase_ = 0;
        terrainStartupPresentedPhase_ = 0;
        terrainCoverageDirty_ = true;
        terrain_trace::instant(late ? "late_hierarchy_morph_started" : "startup_hierarchy_morph_started", {}, deepest);
    }
}

std::unique_ptr<Texture> Renderer::Impl::createTerrainTexture(const HeightTile& tile) {
    const auto priority = tile.id.zoom == 0 ? Priority::coarseTerrain : Priority::shownRelief;
    if (!terrainDescriptors_) {
        // The fixed upper bound includes current, transitioning, and
        // fence-retired sets. Allocation and freeing stay on the render thread.
        constexpr std::uint32_t capacity = 1536;
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, capacity};
        auto pool = vkInfo<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        pool.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        pool.maxSets = capacity;
        pool.poolSizeCount = 1;
        pool.pPoolSizes = &size;
        auto descriptors = std::make_shared<TextureDescriptorPool>(device_);
        checkGpuAllocation(vkCreateDescriptorPool(device_, &pool, nullptr, &descriptors->handle),
                           "Vulkan terrain descriptor pool creation");
        terrainDescriptors_ = std::move(descriptors);
    }
    const auto rows = HeightTile::side * (tile.shorePlanes.empty() ? 1U : 2U);
    auto texture = createWritableTexture({HeightTile::side, rows}, nullptr, priority, terrainDescriptors_, tile.id);
    if (!terrainIndices_.buffer) {
        auto indices = std::array<std::uint16_t, (terrainIndicesPerQuadrant + parentIndicesPerQuadrant + shoreIndicesPerQuadrant) * 4>{};
        auto next = indices.begin();
        constexpr auto side = HeightTile::intervals + 1;
        // The high bit selects a doubled lattice. Even vertices are the
        // original samples. Odd ones can move along a shared triangle edge
        // to the charted waterline (see terrain.vert).
        struct Layout { int stride, factor; };
        static_assert((2 * side - 1) * (2 * side - 1) <= 0x8000);
        for (const auto [stride, factor] : {Layout{1, 1}, Layout{2, 1}, Layout{1, 2}}) {
            const int row = (side - 1) * factor + 1;
            for (int quadrant = 0; quadrant < 4; ++quadrant) {
                const auto [x0, y0, x1, y1] = terrainGridBounds(quadrant);
                for (int y = y0 * factor; y < y1 * factor; y += stride) {
                    for (int x = x0 * factor; x < x1 * factor; x += stride) {
                        const auto nw = (factor == 1 ? 0 : 0x8000) + y * row + x;
                        const auto ne = nw + stride;
                        const auto sw = nw + stride * row;
                        for (int vertex : {nw, ne, sw, ne, sw + stride, sw}) {
                            *next++ = static_cast<std::uint16_t>(vertex);
                        }
                    }
                }
            }
        }
        createBuffer(terrainIndices_, sizeof(indices), BufferPurpose::terrainIndex, Priority::coarseTerrain);
        std::memcpy(terrainIndices_.mapped, indices.data(), sizeof(indices));
    }
    auto* next = texture->staging.mapped;
    const auto packSample = [&next](std::int16_t elevation, TerrainSurface surface, int residual, unsigned distance) {
        const auto code = static_cast<std::uint16_t>(static_cast<int>(elevation) + 32768);
        *next++ = static_cast<std::byte>(code & 255);
        *next++ = static_cast<std::byte>(code >> 8);
        // Two material bits leave six bits for distance to charted land.
        *next++ = static_cast<std::byte>(static_cast<unsigned>(surface) | (distance << 2));
        *next++ = static_cast<std::byte>(128 + residual);
    };
    for (std::size_t i = 0; i < tile.elevations.size(); ++i) {
        if (tile.shorePlane(i)) {
            const auto z = tile.reliefElevation(i);
            const auto whole = static_cast<std::int16_t>(std::lround(z));
            packSample(whole, tile.classification[i], static_cast<int>(std::lround((z - whole) * 100)),
                       tile.shoreDistance(i));
        } else {
            packSample(tile.elevations[i], tile.classification[i],
                       tile.residualCentimetres.empty() ? 0 : tile.residualCentimetres[i], tile.shoreDistance(i));
        }
    }
    for (float plane : tile.shorePlanes) {
        const auto whole = static_cast<std::int16_t>(std::lround(plane));
        packSample(whole, TerrainSurface::unknown, static_cast<int>(std::lround((plane - whole) * 100)), 0);
    }
    return texture;
}

std::vector<TerrainTileId> Renderer::Impl::terrainReplacementBatch(std::size_t uploadLimit) const {
    struct Candidate {
        std::vector<TerrainTileId> neighbors;
        bool blocked{};
    };
    std::map<TerrainTileId, Candidate> candidates;
    for (const auto& [id, tile] : wantedTerrain_) {
        const auto resident = terrain_.find(id);
        if (resident == terrain_.end() || resident->second.lastDraw == 0 ||
            resident->second.lastDraw != lastTerrainDraw_) continue;
        const auto previous = resident->second.source.lock();
        if (!previous || previous == tile || sameTerrainSurface(*previous, *tile)) continue;
        candidates.try_emplace(id);
    }
    for (auto& [id, candidate] : candidates) {
        if (!id.zoom) continue;
        const auto& tile = *wantedTerrain_.at(id);
        const auto previous = terrain_.at(id).source.lock();
        if (!previous) {
            candidate.blocked = true;
            continue;
        }
        const int count = 1 << id.zoom;
        for (int dy : {-1, 0, 1}) {
            for (int dx : {-1, 0, 1}) {
                if ((!dx && !dy) || id.y + dy < 0 || id.y + dy >= count) continue;
                const TerrainTileId other{id.zoom, (id.x + dx + count) % count, id.y + dy};
                const auto neighbor = terrain_.find(other);
                const auto next = wantedTerrain_.find(other);
                if (neighbor == terrain_.end() || next == wantedTerrain_.end() ||
                    neighbor->second.lastDraw != lastTerrainDraw_) continue;
                const auto oldNeighbor = neighbor->second.source.lock();
                if (!oldNeighbor || terrainBoundaryMatches(tile, *previous, dx, dy, true) ||
                    terrainBoundaryMatches(tile, *oldNeighbor, dx, dy)) continue;
                if (!candidates.contains(other) || !terrainBoundaryMatches(tile, *next->second, dx, dy)) {
                    candidate.blocked = true;
                } else {
                    candidate.neighbors.push_back(other);
                }
            }
        }
    }
    std::set<TerrainTileId> accepted;
    for (const auto& [id, candidate] : candidates) {
        if (accepted.contains(id)) continue;
        std::vector<TerrainTileId> frontier{id};
        std::set<TerrainTileId> group{id};
        bool ready = true;
        while (!frontier.empty() && ready) {
            const auto& member = candidates.at(frontier.back());
            frontier.pop_back();
            ready = !member.blocked;
            for (const auto& neighbor : member.neighbors) {
                if (!accepted.contains(neighbor) && group.insert(neighbor).second) frontier.push_back(neighbor);
            }
        }
        if (!ready) continue;
        // A connected group may exceed the normal upload allowance. Upload
        // it as the only group so a shared edge never changes in two waves.
        if (!accepted.empty() && accepted.size() + group.size() > uploadLimit) continue;
        accepted.insert(group.begin(), group.end());
        if (accepted.size() >= uploadLimit) break;
    }
    return {accepted.begin(), accepted.end()};
}

std::size_t Renderer::Impl::prepareTerrain(View view, int width, int height) {
    const terrain_trace::Scope preparation("terrain_draw_preparation");
    terrainUploadPending_ = false;
    terrainTransitionPending_ = false;
    blockedReliefHeadroom_.reset();
    blockedReliefOffscreen_.reset();
    const auto previousAdmission = std::exchange(nextTerrainAdmission_, std::nullopt);
    // Stop resubmitting terrain while chart uploads need its allocations.
    // The pending terrain fences can then retire and make the chart retryable.
    const bool chartWaiting = blockedChartGeometryTerrain_ || blockedChartRasterTerrain_;
    const bool missingCoverage = !shadesChart(view) && protectsNauticalCoverage(view) &&
        chartGeometryLimit_ == ChartGeometryLimit::coverage;
    const bool drawTerrain = depthFormat_ != VK_FORMAT_UNDEFINED && showsRelief(view, width, height) && !wantedTerrain_.empty() &&
        !chartWaiting && !missingCoverage;
    const auto frameStarted = Clock::now();
    if (terrainStartup_ == TerrainStartup::blending &&
        (terrainStartupPresentedPhase_ == 65535 || !drawTerrain || !terrain_.contains(TerrainTileId{}))) {
        finishTerrainStartup(frameStarted);
    }
    if (terrainReplacementStart_ && (!drawTerrain || terrainReplacementPresentedPhase_ == 65535)) {
        for (auto& [id, geometry] : terrain_) {
            if (!geometry.previous) continue;
            retireTerrainTexture(std::move(geometry.previous->texture));
            geometry.previous.reset();
        }
        terrainReplacementStart_.reset();
    }
    if (!drawTerrain) {
        visibleTerrain_.clear();
        settledTerrainView_.reset();
        terrainCoverageDirty_ |= previousAdmission.has_value();
        return 0;
    }

    // Existing textures can still draw if some chart geometry failed to fit.
    // Leave the freed space available for chart retries before uploading more.
    const bool chartLimited = chartGeometryLimit_ != ChartGeometryLimit::none ||
        visibilityReport_.resourceLimitedRasterPages != 0;
    const auto frameView = std::tuple{view, width, height};
    // The settled draw list retains geometry pointers. Uploads, evictions
    // and new wanted generations invalidate it through the coverage flag.
    if (!chartLimited && !terrainCoverageDirty_ && settledTerrainView_ == frameView) return 0;
    settledTerrainView_.reset();
    visibleTerrain_.clear();
    constexpr std::size_t maxUploads = 8;
    // Initial coarse presentation may already have a prepared hierarchy
    // waiting behind it. These small fixed-size textures share one submit.
    const bool staging = terrainStartup_ == TerrainStartup::staging ||
        (terrainStartup_ == TerrainStartup::awaitingRoot && terrainHierarchyPending_.has_value());
    const auto uploadLimit = staging ? 24U : maxUploads;
    constexpr std::size_t maxCachedTiles = 384;
    std::size_t uploaded{}, limited{};
    const auto recordUpload = [&](Clock::time_point started, std::size_t count, std::size_t extraPlanes) {
        uploaded += count;
        geometryActivity_.reliefUploads += count;
        // The coordinated cut remains fixed until its final presentation.
        // Newly uploaded descendants can be used immediately after it.
        terrainCoverageDirty_ |= terrainStartup_ != TerrainStartup::blending;
        if (options_.profile) {
            profile_.reliefUploads += count;
            profile_.reliefUploadBytes += (count + extraPlanes) * HeightTile::side * HeightTile::side * 4;
            profile_.reliefUpload += millis(Clock::now() - started);
        }
    };
    const auto retryUpload = [&] {
        // A pan or a switch to terrain can leave whole chart pages idle
        // below the chart cache limit but above the shared GPU allowance.
        if (reclaimTerrain()) terrainUploadPending_ = true;
        else if (!blockedReliefHeadroom_) {
            // Reclaim at most one extra chart page per frame. Never wait on
            // the render thread for a previous submission to finish.
            if (releaseUnusedPages(true)) terrainUploadPending_ = true;
            for (const auto& page : pages_) {
                if (!page->basemap && page->lastUse > completedSerial_ && page->lastUse < serial_) {
                    blockedReliefOffscreen_ = std::min(page->lastUse, blockedReliefOffscreen_.value_or(page->lastUse));
                }
            }
        }
        const auto headroom = gpuUploadHeadroom();
        blockedReliefHeadroom_ = std::min(headroom, blockedReliefHeadroom_.value_or(headroom));
        for (const auto& [cached, entry] : terrain_) {
            const auto use = entry.texture->lastUse;
            if (cached.zoom && !wantedTerrain_.contains(cached) && use > completedSerial_) {
                blockedReliefOffscreen_ = std::min(use, blockedReliefOffscreen_.value_or(use));
            }
        }
    };

    bool startTransition = false;
    if (terrainStartup_ == TerrainStartup::complete && !terrainReplacementStart_ && !chartLimited) {
        auto batch = terrainReplacementBatch(maxUploads);
        std::vector<std::unique_ptr<Texture>> textures;
        textures.reserve(batch.size());
        const auto started = Clock::now();
        try {
            for (const auto& id : batch) textures.push_back(createTerrainTexture(*wantedTerrain_.at(id)));
        } catch (const GpuBudgetExceeded&) {
            textures.clear();
            limited += batch.size();
            batch.clear();
            retryUpload();
        }
        for (std::size_t i = 0; i < batch.size(); ++i) {
            const auto id = batch[i];
            auto& geometry = terrain_.at(id);
            geometry.previous.emplace(TerrainPreviousSurface{geometry.source.lock(), std::move(geometry.texture)});
            geometry.source = wantedTerrain_.at(id);
            geometry.texture = std::move(textures[i]);
        }
        startTransition = !batch.empty();
        if (startTransition) {
            recordUpload(started, batch.size(), std::ranges::count_if(batch, [&](const auto& id) {
                return !wantedTerrain_.at(id)->shorePlanes.empty();
            }));
        }
    }

    const auto footprintStarted = terrain_trace::now();
    const Point size{static_cast<double>(width), static_cast<double>(height)};
    const auto expanded = displayedSize(view, size);
    const auto viewport = viewportBounds(view, expanded);
    terrain_trace::duration("terrain_viewport_footprint", footprintStarted);
    using TerrainRequest = decltype(wantedTerrain_)::value_type;
    std::vector<const TerrainRequest*> pending;
    bool deferredReplacement = false;
    for (const auto& request : wantedTerrain_) {
        const auto& [id, tile] = request;
        if (chartLimited || (id.zoom && !terrain_.contains(TerrainTileId{}) && pending.empty())) break;
        if (terrainStartup_ == TerrainStartup::blending && terrainStartupTiles_.contains(id)) continue;
        const auto resident = terrain_.find(id);
        const auto previous = resident == terrain_.end() ? nullptr : resident->second.source.lock();
        if (previous && (previous == tile || sameTerrainSurface(*previous, *tile))) {
            resident->second.source = tile;
            continue;
        }
        // Never restart admission against the parent. A visible replacement
        // waits until it can transition alongside its affected neighbors.
        if (previous && resident->second.lastDraw != 0 && resident->second.lastDraw == lastTerrainDraw_) {
            deferredReplacement = true;
            continue;
        }
        pending.push_back(&request);
    }

    // The loader keeps a guard band around the visible extent. Give visible
    // requests first use of a limited upload batch while preserving zoom
    // order within each group.
    if (!staging && terrain_.contains(TerrainTileId{}) && uploaded < uploadLimit &&
        pending.size() > uploadLimit - uploaded) {
        std::stable_partition(pending.begin(), pending.end(), [&](const auto* request) {
            return terrainIntersectsViewport(request->first, viewport);
        });
    }
    for (const auto* request : pending) {
        const auto& [id, tile] = *request;
        if (id.zoom && !terrain_.contains(TerrainTileId{})) break;
        const auto resident = terrain_.find(id);
        if (uploaded >= uploadLimit) {
            terrainUploadPending_ = true;
            ++limited;
            continue;
        }
        if (terrain_.size() >= maxCachedTiles && resident == terrain_.end() && !reclaimTerrain()) {
            ++limited;
            continue;
        }
        const auto started = Clock::now();
        try {
            auto texture = createTerrainTexture(*tile);
            if (resident == terrain_.end()) {
                terrain_.emplace(id, TerrainGeometry{tile, std::move(texture)});
            } else {
                auto& geometry = resident->second;
                if (geometry.previous) {
                    retireTerrainTexture(std::move(geometry.previous->texture));
                    geometry.previous.reset();
                }
                retireTerrainTexture(std::move(geometry.texture));
                geometry.source = tile;
                geometry.texture = std::move(texture);
            }
        } catch (const GpuBudgetExceeded&) {
            retryUpload();
            ++limited;
            continue;
        }
        recordUpload(started, 1, !tile->shorePlanes.empty());
    }

    const auto now = Clock::now();
    advanceTerrainStartup(now, viewport, uploaded > 0 && !startTransition && !terrainReplacementStart_);
    const bool blendingStartup = terrainStartup_ == TerrainStartup::blending;
    if (terrainStartup_ == TerrainStartup::staging || blendingStartup) terrainTransitionPending_ = true;
    std::uint32_t startupPhase = 65535;
    if (blendingStartup) {
        const auto phase = std::clamp(std::chrono::duration<double>(now - *terrainStartupTime_) /
                                     terrainRefinementDuration, 0.0, 1.0);
        const auto nextPhase = static_cast<std::uint32_t>(std::lround(65535 * phase * phase * (3.0 - 2.0 * phase)));
        // Keep an intermediate presentation even when one Vulkan frame
        // used the entire time interval.
        startupPhase = std::min(nextPhase, terrainStartupPresentedPhase_ + 32768);
        terrainCoverageDirty_ |= (startupPhase == 0) != (terrainStartupPhase_ == 0);
        terrainStartupPhase_ = startupPhase;
        terrain_trace::instant("startup_hierarchy_morph", {}, startupPhase);
    }
    if (startTransition) {
        terrainReplacementStart_ = now;
        terrainReplacementPresentedPhase_ = 0;
    }
    std::uint32_t replacementPhase = 65535;
    if (terrainReplacementStart_) {
        const std::chrono::duration<double> elapsed = now - *terrainReplacementStart_;
        const std::chrono::duration<double> duration = terrainSourceTransitionDuration;
        const double phase = std::clamp(elapsed / duration, 0.0, 1.0);
        const auto nextPhase = static_cast<std::uint32_t>(std::lround(65535 * phase * phase * (3.0 - 2.0 * phase)));
        // Base the step on a successful presentation. A delayed frame
        // cannot skip the transition or retire the source it still shows.
        replacementPhase = std::min(nextPhase, terrainReplacementPresentedPhase_ + 21845);
        terrainReplacementPhase_ = replacementPhase;
        terrainTransitionPending_ = true;
        terrain_trace::instant("source_replacement_morph", {}, replacementPhase);
    }
    if (terrainCoverageDirty_ || terrainCoverageViewport_ != viewport ||
        (previousAdmission && now >= *previousAdmission)) {
        buildTerrainCoverage(view, height, viewport, now);
    }
    const terrain_trace::Scope drawList("terrain_draw_list");
    const auto basis = viewBasis(view);
    const Point forward{-basis.horizontal.y, basis.horizontal.x};
    const auto projection = ReliefProjection(view, height);
    const auto eye = terrainLodCamera(view);
    const Point clipHalf{width * view.metersPerPixel * 0.5, height * view.metersPerPixel * 0.5};
    const auto sine = std::abs(projection.sine);
    const auto cosine = std::abs(projection.cosine);
    const double lift = sine > 0.0 && !shadesChart(view) ? sine * projection.heightLimit : 0.0;
    constexpr double anchorSpan = worldWidth / HeightTile::intervals;
    constexpr double projectionRoundoff = 8.0 * std::numeric_limits<float>::epsilon();
    terrainDepthHalfSpan_ = 1.0;
    std::vector<float> edgeAdmissions(4 * terrainCoverage_.size());
    for (auto draw : terrainCoverage_) {
        auto box = terrainTileBounds(terrainRegion(draw));
        const auto nearest = std::round((view.center.x - box.center().x) / worldWidth);
        for (int copy = -1; copy <= 1; ++copy) {
            draw.shift = (nearest + copy) * worldWidth;
            const Bounds shown{box.west + draw.shift, box.south, box.east + draw.shift, box.north};
            if (!shown.intersects(viewport)) continue;
            draw.sourceContributes = !draw.id.zoom;
            draw.sourceAdmitted = !draw.id.zoom;
            draw.replacementPhase = replacementPhase;
            if (draw.id.zoom && blendingStartup) {
                draw.startupBlend = true;
                draw.replacementPhase = startupPhase;
                terrain_trace::instant("startup_tile_morph", draw.id, startupPhase);
                const Bounds visible{std::max(shown.west, viewport.west), std::max(shown.south, viewport.south),
                                     std::min(shown.east, viewport.east), std::min(shown.north, viewport.north)};
                draw.sourceContributes = startupPhase > 0 && terrainLodDistance(eye, visible) < terrainLodEnd(draw.id.zoom);
                draw.sourceAdmitted = startupPhase == 65535 && draw.sourceContributes;
            } else if (draw.id.zoom) {
                if (!draw.geometry->exposed) {
                    draw.geometry->exposed = now;
                    terrain_trace::instant("tile_admission_started", draw.id, static_cast<std::int64_t>(serial_));
                }
                const std::chrono::duration<float> elapsed = now - *draw.geometry->exposed;
                const std::chrono::duration<float> duration = terrainRefinementDuration;
                const auto phase = 1.0F - std::min(elapsed / duration, 1.0F);
                draw.admissionMorph = std::round(65535.0F * phase) / 65535.0F;
                const auto ready = *draw.geometry->exposed + terrainRefinementDuration;
                if (now < ready) {
                    terrainTransitionPending_ = true;
                    nextTerrainAdmission_ = std::min(ready, nextTerrainAdmission_.value_or(ready));
                    terrain_trace::instant("parent_child_morph", draw.id,
                                           static_cast<std::int64_t>(std::lround(65535.0F * phase)));
                }
                if (draw.admissionMorph < 1.0F) {
                    const Bounds visible{std::max(shown.west, viewport.west), std::max(shown.south, viewport.south),
                                         std::min(shown.east, viewport.east), std::min(shown.north, viewport.north)};
                    draw.sourceContributes = terrainLodDistance(eye, visible) < terrainLodEnd(draw.id.zoom);
                    draw.sourceAdmitted = now >= ready && draw.sourceContributes;
                }
                for (const auto group : draw.edgeGroups) {
                    edgeAdmissions[group] = std::max(edgeAdmissions[group], draw.admissionMorph);
                }
            }
            const auto center = shown.center();
            const Point half{(shown.east - shown.west) / 2, (shown.north - shown.south) / 2};
            const Point offset{center.x - view.center.x, center.y - view.center.y};
            const auto along = std::abs(dot(offset, forward));
            const auto halfForward = std::abs(forward.x) * half.x + std::abs(forward.y) * half.y;
            const auto depth = (along + halfForward) * projection.sine + projection.heightLimit * projection.cosine;
            terrainDepthHalfSpan_ = std::max(terrainDepthHalfSpan_, depth);
            // The parent's collapsed knots stay inside each aligned patch. Use the full
            // shader height limit for both source transitions and normal terrain.
            // Guard against rounding in the shader's float lattice origin and projection.
            const auto guard = 2.0 * view.metersPerPixel + projectionRoundoff *
                (std::abs(offset.x) + std::abs(offset.y) + half.x + half.y + 2.0 * anchorSpan);
            const auto halfRight = std::abs(basis.horizontal.x) * half.x + std::abs(basis.horizontal.y) * half.y;
            draw.outsideClip = std::abs(dot(offset, basis.horizontal)) - halfRight > clipHalf.x + guard ||
                (std::isfinite(lift) &&
                 (along - halfForward) * cosine - lift > clipHalf.y + guard + projectionRoundoff * lift);
            visibleTerrain_.push_back(draw);
        }
    }
    const terrain_trace::Scope edgeState("terrain_edge_corner_state");
    struct CornerPhase {
        TerrainEdge mode{};
        float phase{};
        bool locked{};
        int coarsest{maximumTerrainZoom};
        int finest{};
    };
    std::vector<CornerPhase> corners(terrainCornerGroupCount_);
    for (const auto& draw : visibleTerrain_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            auto& phase = corners[draw.cornerGroups[corner]];
            const auto mode = [&](int side) { return static_cast<TerrainEdge>((draw.edgeModes >> (2 * side)) & 3U); };
            phase.coarsest = std::min(phase.coarsest, draw.id.zoom);
            phase.finest = std::max(phase.finest, draw.id.zoom);
            for (const auto side : terrainCornerSides[corner]) {
                if (mode(side) == TerrainEdge::collapse) phase.coarsest = std::min(phase.coarsest, draw.id.zoom - 1);
            }
            const auto lock = draw.cornerLocks[corner];
            if (lock >= 0) {
                phase.mode = mode(lock);
                phase.phase = edgeAdmissions[draw.edgeGroups[lock]];
                phase.locked = true;
            } else if (!phase.locked) {
                for (const auto side : terrainCornerSides[corner]) {
                    phase.mode = std::max(phase.mode, mode(side));
                    phase.phase = std::max(phase.phase, edgeAdmissions[draw.edgeGroups[side]]);
                }
            }
        }
    }
    for (auto& draw : visibleTerrain_) {
        for (std::size_t corner = 0; corner < terrainCornerSides.size(); ++corner) {
            const auto& phase = corners[draw.cornerGroups[corner]];
            const bool collapse = draw.id.zoom > phase.coarsest;
            if (!collapse && (draw.id.zoom < phase.finest || phase.mode == TerrainEdge::pin)) {
                draw.pinnedCorners |= 1U << corner;
            }
            const auto value = collapse ? 255U : static_cast<std::uint32_t>(std::lround(255.0F * phase.phase));
            draw.cornerAdmissions |= value << (8 * corner);
        }
        for (std::size_t side = 0; side < draw.edgeGroups.size(); ++side) {
            const auto admission = static_cast<std::uint32_t>(std::lround(255.0F * edgeAdmissions[draw.edgeGroups[side]]));
            draw.edgeAdmissions |= admission << (8 * side);
        }
        const auto hasShore = [](const TerrainGeometry& geometry) {
            const auto tile = geometry.source.lock();
            return (tile && !tile->shoreDistances.empty()) ||
                   (geometry.previous && geometry.previous->source && !geometry.previous->source->shoreDistances.empty());
        };
        draw.shoreGrid = hasShore(*draw.geometry) || hasShore(*draw.parent);
        draw.parentGrid = !draw.shoreGrid && terrainUsesParentGrid(draw, eye);
    }
    if (!chartLimited && !deferredReplacement && limited == 0 && !terrainTransitionPending_ &&
        terrainStartup_ == TerrainStartup::complete) {
        settledTerrainView_ = frameView;
    }
    return limited;
}

std::size_t Renderer::Impl::gpuUploadHeadroom() const {
    if (!options_.resources) return 0;
    const auto usage = options_.resources->snapshot();
    const auto available = [](std::size_t capacity, std::size_t used) { return capacity - std::min(capacity, used); };
    const auto gpuFree = available(usage.budget.gpuBytes, usage.gpuBytes);
    if (usage.budget.sharedBytes == 0) return gpuFree;
    const auto sharedFree = available(available(usage.budget.sharedBytes, usage.cpuBytes), usage.gpuBytes);
    return std::min(gpuFree, sharedFree);
}

bool Renderer::Impl::pollCompletedFrames(const char* operation) {
    const auto previous = completedSerial_;
    for (const auto& frame : frames_) {
        if (frame.serial <= completedSerial_) continue;
        const auto status = vkGetFenceStatus(device_, frame.ready);
        if (status == VK_NOT_READY) continue;
        check(status, operation);
        completedSerial_ = frame.serial;
    }
    return completedSerial_ != previous;
}

bool Renderer::Impl::reliefUploadMayRetry() {
    if (terrainUploadPending_) return true;
    if (!blockedReliefHeadroom_) return false;
    if (pollCompletedFrames()) {
        releaseCompletedTextures();
        releaseEmptyPages();
    }
    return gpuUploadHeadroom() > *blockedReliefHeadroom_ ||
           (blockedReliefOffscreen_ && *blockedReliefOffscreen_ <= completedSerial_);
}

std::size_t Renderer::Impl::recordTerrain(VkCommandBuffer commands, View view, ViewBasis basis,
                                         int width, int height) const {
    if (visibleTerrain_.empty() || view.relief.opacity <= 0.0F ||
        (!view.relief.showLand && !view.relief.showWater)) return 0;
    const terrain_trace::Scope recording("terrain_draw_record");
    const auto projection = ReliefProjection(view, height);
    const auto eye = terrainLodCamera(view);
    const float right = static_cast<float>(basis.horizontal.x);
    const float forward = static_cast<float>(basis.horizontal.y);
    const std::uint32_t flags = static_cast<unsigned>(view.relief.showLand) |
        (static_cast<unsigned>(view.relief.showWater) << 1) |
        (static_cast<unsigned>(shadesChart(view)) << 2) |
        (static_cast<unsigned>(view.relief.mode == ReliefPresentation::exploration) << 3);
    TerrainTransform transform{
        {}, {right, forward}, {},
        {static_cast<float>(2.0 / (width * view.metersPerPixel)),
         static_cast<float>(-2.0 / (height * view.metersPerPixel))},
        0, static_cast<float>(projection.cosine), static_cast<float>(projection.sine),
        static_cast<float>(0.49 / terrainDepthHalfSpan_), static_cast<float>(view.center.y),
        static_cast<float>(projection.heightLimit), projection.landExaggeration, projection.depthExaggeration,
        reliefSunDirection(view.relief), view.relief.shadeStrength, view.relief.opacity,
        paletteLight(requestedBasemapPalette_), flags};
    transform.lodEyeOffset = {
        static_cast<float>(std::remainder(eye.observer.x - view.center.x, worldWidth)),
        static_cast<float>(eye.observer.y - view.center.y)};
    transform.lodEyeHeight = static_cast<float>(eye.height);
    const auto coarsest = std::ranges::min_element(visibleTerrain_, {}, [](const auto& draw) { return draw.id.zoom; });
    const auto anchorStep = std::ldexp(worldWidth / HeightTile::intervals, -coarsest->id.zoom);
    const Point origin{-std::remainder(view.center.x + worldWidth * 0.5, anchorStep),
                       -std::remainder(view.center.y + worldWidth * 0.5, anchorStep)};
    transform.origin = {static_cast<float>(origin.x), static_cast<float>(origin.y)};
    const auto pipeline = shadesChart(view) ? terrainShadePipeline_ : terrainPipeline_;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindIndexBuffer(commands, terrainIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
    std::size_t recorded{};
    for (const auto& draw : visibleTerrain_) {
        // Keep these patches in the lattice and morph computations that adjacent draws share.
        if (draw.outsideClip) continue;
        const auto tile = terrainTileBounds(draw.id);
        const auto step = std::ldexp(worldWidth / HeightTile::intervals, -draw.id.zoom);
        transform.step = static_cast<float>(step);
        // Equivalent geographic knots use one integer lattice expression,
        // even when the neighboring draw uses half or twice this step.
        transform.latticeOrigin = {
            static_cast<std::int32_t>(std::llround((tile.west + draw.shift - view.center.x - origin.x) / step)),
            static_cast<std::int32_t>(std::llround((tile.north - view.center.y - origin.y) / step))};
        if (draw.startupBlend) {
            transform.startupOffset = {draw.id.x * HeightTile::intervals, draw.id.y * HeightTile::intervals};
        }
        const auto childPosition = static_cast<std::uint32_t>(draw.id.x % 2 + 2 * (draw.id.y % 2));
        transform.flags = flags | (static_cast<std::uint32_t>(draw.quadrant) << 4) | (childPosition << 7) |
            (draw.replacementPhase << 9) | (static_cast<std::uint32_t>(draw.geometry->previous.has_value()) << 25) |
            (static_cast<std::uint32_t>(draw.parent->previous.has_value()) << 26) | (draw.pinnedCorners << 27);
        transform.edgeModes = draw.edgeModes | (draw.cornerAdmissions & 0xffffff00U);
        transform.inverseLodEnd = draw.id.zoom ? static_cast<float>(1.0 / terrainLodEnd(draw.id.zoom)) : 0.0F;
        transform.patchAdmission = (draw.cornerAdmissions & 255U) << 16 |
            static_cast<std::uint32_t>(std::lround(65535.0F * draw.admissionMorph));
        if (draw.startupBlend) transform.patchAdmission |= static_cast<std::uint32_t>(draw.id.zoom) << 24;
        transform.edgeAdmissions = draw.edgeAdmissions;
        vkCmdPushConstants(commands, terrainLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(transform), &transform);
        const auto previousDescriptor = [](const TerrainGeometry& geometry) {
            return geometry.previous ? geometry.previous->texture->descriptor : geometry.texture->descriptor;
        };
        const std::array descriptors{draw.geometry->texture->descriptor, draw.parent->texture->descriptor,
                                     draw.startupBlend ? terrain_.at(TerrainTileId{}).texture->descriptor :
                                         previousDescriptor(*draw.geometry), previousDescriptor(*draw.parent)};
        vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, terrainLayout_, 0,
                                descriptors.size(), descriptors.data(), 0, nullptr);
        const auto stride = draw.shoreGrid ? shoreIndicesPerQuadrant :
            draw.parentGrid ? parentIndicesPerQuadrant : terrainIndicesPerQuadrant;
        const auto offset = draw.shoreGrid ? 4 * (terrainIndicesPerQuadrant + parentIndicesPerQuadrant) :
            draw.parentGrid ? 4 * terrainIndicesPerQuadrant : 0;
        const auto quadrant = draw.quadrant == wholeTerrainTile ? 0 : draw.quadrant;
        vkCmdDrawIndexed(commands, terrainIndexCount(draw), 1, offset + quadrant * stride, 0, 0);
        ++recorded;
    }
    terrain_trace::instant("terrain_draw_calls", {}, recorded);
    return recorded;
}

std::size_t Renderer::Impl::recordMooringChains(VkCommandBuffer commands) const {
    if (mooringChains_.empty() || !mooringChainPipeline_) return 0;
    // Dark galvanized steel. Night and dusk keep it a little lighter than
    // their dimmed seabed, so the chain stays readable without glare.
    std::array<float, 4> color{0.20F, 0.21F, 0.23F, 0.92F};
    if (requestedBasemapPalette_ == ChartPalette::dusk) color = {0.27F, 0.28F, 0.30F, 0.9F};
    if (requestedBasemapPalette_ == ChartPalette::night) color = {0.27F, 0.25F, 0.24F, 0.85F};
    // Chains share the terrain depth range. Nearer relief hides them.
    const auto terrainDepth = chartViewport(0.5F, 1.0F);
    vkCmdSetViewport(commands, 0, 1, &terrainDepth);
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, mooringChainPipeline_);
    for (auto chain : mooringChains_) {
        chain.color = color;
        vkCmdPushConstants(commands, mooringChainLayout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
                           0, sizeof(chain), &chain);
        vkCmdDraw(commands, 6, 1, 0, 0);
    }
    const auto full = chartViewport(0.0F, 1.0F);
    vkCmdSetViewport(commands, 0, 1, &full);
    return mooringChains_.size();
}

std::size_t Renderer::Impl::recordRelief(VkCommandBuffer commands, View view, ViewBasis basis,
                                        int width, int height, std::span<const VisibleTile> coastline,
                                        std::span<const VisibleTile> fills) const {
    const bool protectChart = protectsNauticalCoverage(view);
    if (visibleTerrain_.empty() || view.relief.opacity <= 0.0F ||
        (!view.relief.showLand && !view.relief.showWater)) {
        // Fills are selected only when nautical overlays are enabled. Keep
        // them as a fallback while waiting for the first drawable patch.
        return recordBackground(commands, view, basis, width, height, coastline, false) +
               recordNative(commands, view, basis, width, height, fills);
    }

    const auto depthRange = [&](float minimum, float maximum) {
        const auto viewport = chartViewport(minimum, maximum);
        vkCmdSetViewport(commands, 0, 1, &viewport);
    };
    std::size_t draws{};
    if (view.relief.opacity < 1.0F || !view.relief.showLand || !view.relief.showWater) {
        draws += recordBackground(commands, view, basis, width, height, coastline, false);
        if (!protectChart) draws += recordNative(commands, view, basis, width, height, fills);
    }
    constexpr float chartDepth = 0.5F;
    if (protectChart) {
        // Exact active ENC coverage and its areas write reserved depth
        // before the approximate visual terrain, preserving nautical colors.
        depthRange(chartDepth, chartDepth);
        draws += recordNative(commands, view, basis, width, height, fills, false, false, nullptr, true);
    }
    depthRange(chartDepth, 1);
    draws += recordTerrain(commands, view, basis, width, height);
    depthRange(0, 1);
    return draws + recordBackground(commands, view, basis, width, height, coastline, true);
}

} // namespace chart
