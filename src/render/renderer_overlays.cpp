/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/renderer_impl.hpp"

namespace chart {
namespace {

std::optional<std::uint32_t> overlayVertexStart(const OverlayFrame& frame, const OverlayDraw& draw) {
    if (frame.packed) {
        const auto start = frame.packedOffsets.find(draw.id);
        if (start == frame.packedOffsets.end()) return {};
        return start->second;
    }
    return draw.firstVertex;
}

// Geometry is projected to SDL pixels by ChartCoordinates. The flag tells the
// shader that these colors are literal rather than ENC tokens.
ChartTransform screenTransform(int width, int height) {
    constexpr unsigned literalColors = 2;
    return {{-1, -1}, {2.0F / width, 2.0F / height}, {2.0F / width, 2.0F / height},
            {1, 0}, {0, 1}, 1, 0, literalColors, 0, {}};
}

double terrainAdmission(std::uint32_t packed, int index) {
    return static_cast<double>((packed >> (8 * index)) & 255U) / 255.0;
}

double overlayTerrainMorph(const OverlayTerrainPatch& patch, const std::array<std::int32_t, 4>& grid,
                           int x, int y, TerrainLodCamera camera, Point position) {
    const auto zoom = patch.tile->id.zoom;
    if (zoom == 0) return 0.0;
    const auto blend = patch.startupRoot ? static_cast<double>(patch.replacementPhase) / 65535.0 : 1.0;
    const auto distance = terrainLodMorphFactor(terrainLodDistance(camera, position), zoom) * blend;
    const bool west = x == grid[0];
    const bool east = x == grid[2];
    const bool north = y == grid[1];
    const bool south = y == grid[3];
    if ((west || east) && (north || south)) {
        const auto corner = north ? (west ? 0 : 1) : (west ? 3 : 2);
        if (patch.pinnedCorners & (1U << corner)) return 0.0;
        return std::max(distance, terrainAdmission(patch.cornerAdmissions, corner));
    }
    const auto side = y == grid[1] ? 0 : x == grid[2] ? 1 : y == grid[3] ? 2 : x == grid[0] ? 3 : -1;
    if (side < 0) return std::max(distance, static_cast<double>(patch.admissionMorph));
    switch (static_cast<TerrainEdge>((patch.edgeModes >> (2 * side)) & 3U)) {
        case TerrainEdge::collapse: return 1.0;
        case TerrainEdge::pin: return 0.0;
        default: return std::max(distance, terrainAdmission(patch.edgeAdmissions, side));
    }
}

double terrainShoreline(const HeightTile& tile, std::size_t i, double elevation) {
    const auto material = tile.classification[i];
    if (const auto distance = tile.shoreDistance(i)) {
        return (material == TerrainSurface::land ? distance : -distance) / 40.0;
    }
    if (material == TerrainSurface::land) return std::max(std::abs(elevation), 1.0);
    if (material == TerrainSurface::water || material == TerrainSurface::drying) return -std::abs(elevation);
    return elevation;
}

std::optional<double> sampleOverlayTerrain(const OverlayTerrainPatch& patch, Point position,
                                           const ReliefProjection& projection, TerrainLodCamera camera,
                                           const ReliefStyle& style) {
    constexpr auto intervals = HeightTile::intervals;
    const auto bounds = terrainTileBounds(patch.tile->id);
    const auto step = (bounds.east - bounds.west) / intervals;
    const Point origin{bounds.west + patch.shift, bounds.north};
    const Point probe{(position.x - origin.x) / step, (origin.y - position.y) / step};
    const auto grid = terrainGridBounds(patch.quadrant);
    constexpr double epsilon = 1e-8;
    if (probe.x < grid[0] - epsilon || probe.x > grid[2] + epsilon ||
        probe.y < grid[1] - epsilon || probe.y > grid[3] + epsilon) return {};

    struct Sample { Point grid; double height, shoreline, support, plane; };
    const auto surface = [&](const HeightTile& tile, const HeightTile* previous, std::size_t index, double northing) {
        const auto z = tile.displayElevation(index);
        auto height = projection.height(z, northing);
        auto shoreline = terrainShoreline(tile, index, z);
        double support = tile.shoreDistance(index) ? 1.0 : 0.0;
        double plane = tile.shorePlane(index);
        if (previous) {
            const auto oldElevation = previous->displayElevation(index);
            const auto factor = static_cast<double>(patch.replacementPhase) / 65535.0;
            height = std::lerp(projection.height(oldElevation, northing), height, factor);
            shoreline = std::lerp(terrainShoreline(*previous, index, oldElevation), shoreline, factor);
            support = std::lerp(previous->shoreDistance(index) ? 1.0 : 0.0, support, factor);
            plane = std::lerp(static_cast<double>(previous->shorePlane(index)), plane, factor);
        }
        return Sample{{}, height, shoreline, support, plane};
    };
    const auto vertex = [&](int x, int y) {
        const auto northing = origin.y - y * step;
        const auto morph = overlayTerrainMorph(patch, grid, x, y, camera, {origin.x + x * step, northing});
        Sample sample = surface(*patch.tile, patch.previousTile.get(), HeightTile::sampleIndex(x, y), northing);
        sample.grid = {x - (x % 2) * morph, y - (y % 2) * morph};
        if (morph > 0.0) {
            const auto id = patch.tile->id;
            const auto parentIndex = HeightTile::sampleIndex((id.x % 2) * (intervals / 2) + x / 2,
                                                            (id.y % 2) * (intervals / 2) + y / 2);
            const auto parent = surface(*patch.parent, patch.previousParent.get(), parentIndex, northing + (y % 2) * step);
            sample.height = std::lerp(sample.height, parent.height, morph);
            sample.shoreline = std::lerp(sample.shoreline, parent.shoreline, morph);
            sample.support = std::lerp(sample.support, parent.support, morph);
            sample.plane = std::lerp(sample.plane, parent.plane, morph);
        }
        if (patch.startupRoot) {
            const auto id = patch.tile->id;
            const auto rootScale = std::ldexp(1.0, -id.zoom);
            const Point rootGrid{(id.x * intervals + sample.grid.x) * rootScale,
                                 (id.y * intervals + sample.grid.y) * rootScale};
            const int rootX = std::min(intervals - 1, static_cast<int>(std::floor(rootGrid.x)));
            const int rootY = std::min(intervals - 1, static_cast<int>(std::floor(rootGrid.y)));
            const auto u = rootGrid.x - rootX;
            const auto v = rootGrid.y - rootY;
            const auto rootStep = worldWidth / intervals;
            const auto oldSurface = [&](int column, int row) {
                return surface(*patch.startupRoot, nullptr, HeightTile::sampleIndex(rootX + column, rootY + row),
                               worldWidth * 0.5 - (rootY + row) * rootStep);
            };
            const auto ne = oldSurface(1, 0);
            const auto sw = oldSurface(0, 1);
            const bool southeast = u + v > 1.0;
            const auto opposite = oldSurface(southeast, southeast);
            const auto a = southeast ? 1.0 - v : u;
            const auto b = southeast ? 1.0 - u : v;
            const auto c = 1.0 - a - b;
            const auto phase = static_cast<double>(patch.replacementPhase) / 65535.0;
            sample.height = std::lerp(a * ne.height + b * sw.height + c * opposite.height, sample.height, phase);
            sample.shoreline = std::lerp(a * ne.shoreline + b * sw.shoreline + c * opposite.shoreline,
                                         sample.shoreline, phase);
            sample.support *= phase;
            sample.plane *= phase;
        }
        return sample;
    };

    // Odd knots only move one interval west or north, so at most four
    // nearby cells can contribute to the sample after the CDLOD morph.
    const auto x = std::clamp(static_cast<int>(std::floor(probe.x)), grid[0], grid[2] - 1);
    const auto y = std::clamp(static_cast<int>(std::floor(probe.y)), grid[1], grid[3] - 1);
    const auto lastX = std::min(x + 1, grid[2] - 1);
    const auto lastY = std::min(y + 1, grid[3] - 1);
    std::array<std::array<Sample, 3>, 3> samples{};
    for (int row = y; row <= lastY + 1; ++row) {
        for (int column = x; column <= lastX + 1; ++column) {
            samples[row - y][column - x] = vertex(column, row);
        }
    }
    std::optional<double> highest;
    const auto sampleTriangle = [&](const Sample& a, const Sample& b, const Sample& c) {
        const auto determinant = [](Point u, Point v) { return u.x * v.y - u.y * v.x; };
        const Point ab{b.grid.x - a.grid.x, b.grid.y - a.grid.y};
        const Point ac{c.grid.x - a.grid.x, c.grid.y - a.grid.y};
        const Point ap{probe.x - a.grid.x, probe.y - a.grid.y};
        const auto area = determinant(ab, ac);
        if (std::abs(area) < epsilon) return;
        const auto v = determinant(ap, ac) / area;
        const auto w = determinant(ab, ap) / area;
        const auto u = 1.0 - v - w;
        if (std::min({u, v, w}) < -epsilon) return;
        const auto land = (a.shoreline * u + b.shoreline * v + c.shoreline * w) > 0.0;
        if (!(land ? style.showLand : style.showWater)) return;
        const auto height = a.height * u + b.height * v + c.height * w;
        if (!highest || height > *highest) highest = height;
    };
    // Mirror the doubled shoreline lattice in terrain.vert so overlays
    // meet the same waterline as the rendered triangles, even during LOD changes.
    const auto edge = [&](const Sample& a, const Sample& b) {
        const auto support = std::min(a.support, b.support);
        if (support <= 0 || a.shoreline * b.shoreline >= 0) return a;
        const auto t = a.shoreline / (a.shoreline - b.shoreline);
        const Point point{std::lerp(a.grid.x, b.grid.x, t), std::lerp(a.grid.y, b.grid.y, t)};
        const double plane = std::lerp(a.plane, b.plane, t);
        const auto z = projection.height(plane, origin.y - point.y * step);
        return Sample{point, std::lerp(std::lerp(a.height, b.height, t), z, support), 0, support, plane};
    };
    for (int row = 0; row <= lastY - y; ++row) {
        for (int column = 0; column <= lastX - x; ++column) {
            const auto& nw = samples[row][column];
            const auto& ne = samples[row][column + 1];
            const auto& sw = samples[row + 1][column];
            const auto& se = samples[row + 1][column + 1];
            if (!(nw.support || ne.support || sw.support || se.support)) {
                sampleTriangle(nw, ne, sw);
                sampleTriangle(ne, sw, se);
                continue;
            }
            const auto north = edge(nw, ne), west = edge(nw, sw), center = edge(ne, sw);
            const auto east = edge(ne, se), south = edge(sw, se);
            sampleTriangle(nw, north, west);
            sampleTriangle(north, west, center);
            sampleTriangle(north, ne, center);
            sampleTriangle(ne, center, east);
            sampleTriangle(west, center, sw);
            sampleTriangle(center, sw, south);
            sampleTriangle(center, east, south);
            sampleTriangle(east, south, se);
        }
    }
    return highest;
}

} // namespace

void Renderer::Impl::setRaster(const Raster& raster) {
    if (!raster.bounds.valid() || raster.bounds.west == raster.bounds.east ||
        raster.bounds.south == raster.bounds.north) {
        throw std::invalid_argument("Invalid NOAA raster bounds");
    }
    std::unique_ptr<Texture> texture;
    try {
        texture = createTexture({raster.width, raster.height}, raster.rgba);
        texture->pickAlpha = makePickAlpha(texture->extent, raster.rgba, options_, ResourceKind::overlayRaster);
    } catch (const GpuBudgetExceeded& error) {
        std::clog << "Chart raster upload deferred. " << error.what() << '\n';
        return;
    }
    texture->bounds = raster.bounds;
    if (renderPass_ && !rasterPipeline_) {
        createDrawPipeline(format_, DrawPass::raster, rasterPipeline_);
    }
    pendingRaster_ = std::move(texture);
}

void Renderer::Impl::clearRaster() {
    pendingRaster_.reset();
    if (activeRaster_) {
        retiredTextures_.push_back(std::move(activeRaster_));
    }
    releaseCompletedTextures();
}

OverlayBatchResult Renderer::Impl::applyOverlayBatch(OverlayBatch batch) {
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    const auto started = Clock::now();
    const auto limit = deviceProperties_.limits.maxImageDimension2D;
    for (const auto& overlay : batch.upsert) {
        const auto* raster = std::get_if<OverlayRaster>(&overlay.geometry);
        if (raster && raster->image && (raster->image->width > limit || raster->image->height > limit)) {
            throw std::invalid_argument("Overlay image exceeds the Vulkan device image size");
        }
    }
    auto report = overlays_.scene.apply(std::move(batch));
    overlayView_.reset();
    retireUnusedOverlayTextures(overlays_);
    geometryActivity_.overlayUpdateMilliseconds += millis(Clock::now() - started);
    return report;
}

OverlayBatchResult Renderer::Impl::applyUiBatch(OverlayBatch batch) {
    if (batch.upsert.empty() && batch.remove.empty()) return {};
    for (const auto& item : batch.upsert) {
        if (item.policy.pickable || item.policy.safetyCritical || item.policy.collision != OverlayCollision::ignore ||
            (!std::holds_alternative<OverlayScreenPath>(item.geometry) &&
             !std::holds_alternative<OverlayAnnotation>(item.geometry))) {
            throw std::invalid_argument("UI layer requires non-pickable screen geometry without chart reservations");
        }
    }
    auto report = ui_.scene.apply(std::move(batch));
    uiDirty_ = true;
    retireUnusedOverlayTextures(ui_);
    return report;
}

void Renderer::Impl::projectUi(Point logical, Point drawable) {
    if (!uiDirty_ && !ui_.scene.projectionPending() &&
        (!ui_.generation || (uiSize_ == logical && uiDrawable_ == drawable))) return;
    // No chart camera, coverage, terrain revision or chart layout participates.
    const View screen{};
    ui_.scene.project(ChartCoordinates(screen, logical, drawable), screen, logical, {}, 0);
    retireUnusedOverlayTextures(ui_);
    uiDirty_ = false;
    uiSize_ = logical;
    uiDrawable_ = drawable;
    ++ui_.generation;
}

void Renderer::Impl::retireUnusedOverlayTextures(OverlayLayer& layer) {
    for (auto it = layer.textures.begin(); it != layer.textures.end();) {
        if (!it->second->overlaySource.expired() && layer.scene.containsImage(it->first)) {
            ++it;
        } else {
            retiredTextures_.push_back(std::move(it->second));
            it = layer.textures.erase(it);
        }
    }
}

std::vector<OverlayTerrainPatch> Renderer::Impl::terrainSurfacePatches() const {
    std::vector<OverlayTerrainPatch> patches;
    patches.reserve(visibleTerrain_.size());
    for (const auto& draw : visibleTerrain_) {
        auto tile = draw.geometry->source.lock();
        auto parent = draw.parent->source.lock();
        if (!tile || !parent) continue;
        patches.push_back({std::move(tile), std::move(parent),
                           draw.geometry->previous ? draw.geometry->previous->source : nullptr,
                           draw.parent->previous ? draw.parent->previous->source : nullptr,
                           draw.startupBlend ? terrain_.at(TerrainTileId{}).source.lock() : nullptr,
                           draw.quadrant, draw.edgeModes, draw.edgeAdmissions, draw.cornerAdmissions,
                           draw.pinnedCorners, draw.replacementPhase, draw.admissionMorph, draw.shift});
    }
    return patches;
}

bool Renderer::Impl::updateOverlayTerrain(View view) {
    const terrain_trace::Scope preparation("terrain_overlay_surface");
    std::vector<OverlayTerrainPatch> next;
    if (!visibleTerrain_.empty() && !shadesChart(view) && view.tilt > 0.0 && view.relief.opacity > 0.0F &&
        (view.relief.showLand || view.relief.showWater) && overlays_.scene.hasTerrainOverlays()) {
        next = terrainSurfacePatches();
    }
    if (next == overlayTerrain_) return false;
    overlayTerrain_ = std::move(next);
    ++overlayTerrainRevision_;
    overlayView_.reset();
    return true;
}

void Renderer::Impl::prepareMooringChains(View view, int width, int height) {
    mooringChains_.clear();
    if (reliefMoorings_.empty() || !view.relief.showAids || !view.relief.showWater || view.relief.opacity <= 0.0F ||
        visibleTerrain_.empty() || !showsRelief(view, width, height) || shadesChart(view) ||
        protectsNauticalCoverage(view) || width <= 0 || height <= 0) return;
    const terrain_trace::Scope preparation("mooring_chains");
    const auto computed = overlayTerrain_.empty() ? terrainSurfacePatches() : std::vector<OverlayTerrainPatch>{};
    const auto& patches = overlayTerrain_.empty() ? computed : overlayTerrain_;
    const ReliefProjection projection(view, height);
    const auto eye = terrainLodCamera(view);
    const auto basis = viewBasis(view);
    const Point forward{-basis.horizontal.y, basis.horizontal.x};
    const Point scale{static_cast<double>(chartArea_.extent.width) / width, static_cast<double>(chartArea_.extent.height) / height};
    const auto depthScale = 0.49 / terrainDepthHalfSpan_;
    // Sizes are logical pixels: a short link chain under a buoy symbol.
    const auto pixels = static_cast<float>(scale.y);
    for (const auto& mooring : reliefMoorings_) {
        if (mooring.draw >= visible_.size() || !visible_[mooring.draw].geometry.page) continue;
        std::optional<double> seabed;
        for (const auto& patch : patches) {
            if ((seabed = sampleOverlayTerrain(patch, mooring.anchor, projection, eye, view.relief))) break;
        }
        // A buoy over drying ground or land has nothing to hang into.
        if (!seabed || *seabed * projection.sine > -view.metersPerPixel) continue;
        const Point offset{mooring.anchor.x - view.center.x, mooring.anchor.y - view.center.y};
        const auto distance = dot(offset, forward);
        const auto x = width * 0.5 + dot(offset, basis.horizontal) / view.metersPerPixel;
        const auto surface = height * 0.5 - dot(offset, basis.vertical) / view.metersPerPixel;
        const Point top{x + mooring.offset.x, surface - mooring.offset.y};
        const Point bottom{x, surface - *seabed * projection.sine / view.metersPerPixel};
        if (std::max(top.y, bottom.y) < 0.0 || std::min(top.y, bottom.y) > height ||
            std::max(top.x, bottom.x) < -8.0 || std::min(top.x, bottom.x) > width + 8.0) continue;
        const auto depth = [&](double elevation) {
            return static_cast<float>(0.5 + (distance * projection.sine - elevation * projection.cosine) * depthScale);
        };
        mooringChains_.push_back({
            {static_cast<float>(top.x * scale.x), static_cast<float>(top.y * scale.y),
             static_cast<float>(bottom.x * scale.x), static_cast<float>(bottom.y * scale.y)},
            {depth(0.0), depth(*seabed)},
            {static_cast<float>(chartArea_.extent.width), static_cast<float>(chartArea_.extent.height)},
            {}, 4.5F * pixels, 5.5F * pixels, 1.25F * pixels});
    }
}

void Renderer::Impl::projectOverlays(View view, int width, int height, Point drawable) {
    const Point logical{static_cast<double>(width), static_cast<double>(height)};
    if (overlayView_ == view && overlaySize_ == logical && overlayDrawable_ == drawable &&
        !overlays_.scene.projectionPending()) return;
    const terrain_trace::Scope projectionScope("overlay_projection");
    const auto started = Clock::now();
    const ChartCoordinates coordinates(view, logical, drawable);
    OverlayScene::TerrainProjector terrain;
    if (!overlayTerrain_.empty() && showsRelief(view, width, height) && !shadesChart(view) && view.relief.opacity > 0.0F) {
        const ReliefProjection projection(view, height);
        const auto eye = terrainLodCamera(view);
        const bool protectChart = protectsNauticalCoverage(view);
        terrain = [this, view, &coordinates, projection, eye, protectChart](Point projected) {
            auto pixel = coordinates.screenAtProjected(projected);
            if (protectChart && std::ranges::any_of(active_, [&](const auto* entry) {
                    const auto& chart = *entry->chart;
                    if (chart.rasterPage) return false;
                    const auto point = nearestWorldCopy(projected, chart.bounds.center().x);
                    return chart.bounds.intersects({point.x, point.y, point.x, point.y}) &&
                        coverageContains(chart, projected);
                })) return pixel;

            for (const auto& patch : overlayTerrain_) {
                if (const auto height = sampleOverlayTerrain(patch, projected, projection, eye, view.relief)) {
                    pixel.y -= *height * projection.sine / view.metersPerPixel;
                    break;
                }
            }
            return pixel;
        };
    }
    overlays_.scene.project(coordinates, view, logical, {}, overlayTerrainRevision_, terrain);
    // DPI-only changes can replace generated UI masks without an overlay batch.
    // Retire the superseded textures through the normal in-flight frame fence.
    retireUnusedOverlayTextures(overlays_);
    geometryActivity_.overlayProjectionMilliseconds += millis(Clock::now() - started);
    overlayView_ = view;
    overlaySize_ = logical;
    overlayDrawable_ = drawable;
    ++overlays_.generation;

    overlayObstacles_.clear();
    for (const auto box : overlays_.scene.reservations()) {
        overlayObstacles_.push_back({box.west - width * 0.5, height * 0.5 - box.north,
                                     box.east - width * 0.5, height * 0.5 - box.south});
    }
    if (!std::ranges::equal(chartLayoutObstacles_, overlayObstacles_, [](Bounds a, Bounds b) {
            return a.west == b.west && a.south == b.south && a.east == b.east && a.north == b.north;
        })) {
        chartLayoutObstacles_.swap(overlayObstacles_);
        selectedView_.reset();
    }
}

void Renderer::Impl::prepareGraticule(Frame& frame, View view, Point logical, Point drawable) {
    auto& target = frame.graticule;
    auto& layer = graticule_;
    // Coordinate labels stay clear of the controls. A box that spans much of
    // the window outlines something else, such as the center cursor's lines.
    layer.obstacles.clear();
    if (layer.scene.visible()) {
        for (const auto& draw : ui_.scene.draws()) {
            const auto& box = draw.bounds;
            if (!box.valid() || (box.east - box.west) * (box.north - box.south) > logical.x * logical.y / 4) continue;
            layer.obstacles.push_back(box);
        }
    }
    layer.scene.project(view, logical, drawable, layer.obstacles);
    const auto vertices = layer.scene.vertices();
    if (vertices.empty()) {
        target.count = 0;
        target.generation = 0;
        if (!layer.scene.visible()) {
            target.vertices.reset();
            if (layer.texture) retiredTextures_.push_back(std::move(layer.texture));
        }
        return;
    }
    // The chart comes first. Memory left beside an incomplete chart is for its retry.
    if (visibilityReport_.resourceLimitedTiles || visibilityReport_.resourceLimitedRasterPages) {
        reclaimGraticule();
        target.count = 0;
        target.generation = 0;
        return;
    }
    const auto& image = layer.scene.glyphs().image;
    if (layer.texture && layer.texture->overlaySource.lock() != image) {
        if (layer.texture->lastUse > completedSerial_) retiredTextures_.push_back(std::move(layer.texture));
        layer.texture.reset();
    }
    try {
        while (!layer.texture) {
            try {
                const SymbolAtlas unusedPalette;
                layer.texture = createTexture({image->width, image->height}, image->rgba, &unusedPalette, Priority::visibleChart);
                layer.texture->overlaySource = image;
            } catch (const GpuBudgetExceeded&) {
                // Labels of another display density can still hold the memory.
                if (!waitForRetiredTextures()) throw;
            }
        }
        if (target.generation == layer.scene.generation()) return;
        target.count = 0;
        target.generation = 0;
        if (target.vertices.capacity < vertices.size_bytes()) {
            constexpr VkDeviceSize chunk = 64 * 1024;
            createBuffer(target.vertices, ((vertices.size_bytes() - 1) / chunk + 1) * chunk, BufferPurpose::overlay);
        }
    } catch (const GpuBudgetExceeded&) {
        // The next frame tries again.
        target.count = 0;
        target.generation = 0;
        return;
    }
    std::memcpy(target.vertices.mapped, vertices.data(), vertices.size_bytes());
    target.count = static_cast<std::uint32_t>(vertices.size());
    target.generation = layer.scene.generation();
}

// Lets required chart data replace the grid, which prepareGraticule() then
// admits again if it still fits. Call this before the grid of a new frame.
bool Renderer::Impl::reclaimGraticule() {
    auto& texture = graticule_.texture;
    bool reclaimed = false;
    if (texture) {
        if (texture->lastUse > completedSerial_) retiredTextures_.push_back(std::move(texture));
        else reclaimed = true;
        texture.reset();
        reclaimed |= waitForRetiredTextures();
    }
    for (auto& frame : frames_) {
        auto& grid = frame.graticule;
        if (!grid.vertices.buffer || (frame.serial > completedSerial_ && !waitForSubmittedFrame(frame.serial))) continue;
        grid.vertices.reset();
        grid.count = 0;
        grid.generation = 0;
        reclaimed = true;
    }
    return reclaimed;
}

std::size_t Renderer::Impl::recordGraticule(VkCommandBuffer commands, const GraticuleFrame& frame,
                                            int width, int height) const {
    if (!frame.count || !graticule_.texture) return 0;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_[VertexFormat::general]);
    constexpr VkDeviceSize offset{};
    vkCmdBindVertexBuffers(commands, 0, 1, &frame.vertices.buffer, &offset);
    vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                            0, 1, &graticule_.texture->descriptor, 0, nullptr);
    const auto transform = screenTransform(width, height);
    vkCmdPushConstants(commands, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
    vkCmdDraw(commands, frame.count, 1, 0, 0);
    return 1;
}

void Renderer::Impl::prepareOverlays(OverlayLayer& layer, OverlayFrame& frame) {
    // A fully admitted generation can be recorded again from this frame's
    // buffer. Failed admissions still retry independently for each frame.
    if (frame.complete && frame.generation == layer.generation) {
        layer.limited.clear();
        return;
    }
    frame.complete = false;
    layer.limited.assign(layer.scene.resourceLimited().begin(), layer.scene.resourceLimited().end());
    const auto draws = layer.scene.draws();
    if (draws.empty()) {
        if (layer.scene.vertexCapacity() == 0) {
            frame.vertices.reset();
            frame.meshRevisions.clear();
            frame.packedOffsets.clear();
        }
        return;
    }
    const auto bytes = static_cast<VkDeviceSize>(layer.scene.vertexCapacity()) * sizeof(Vertex);
    const auto allocate = [&](VkDeviceSize capacity, Priority priority = Priority::visibleChart) {
        for (;;) {
            try {
                createBuffer(frame.vertices, capacity, BufferPurpose::overlay, priority);
                frame.meshRevisions.clear();
                return true;
            } catch (const GpuBudgetExceeded&) {
                if (priority != Priority::criticalOverlay || !reclaimBasemapGeometry()) return false;
            }
        }
    };
    if (frame.vertices.capacity < bytes) {
        constexpr VkDeviceSize chunk = 64 * 1024;
        allocate(((bytes - 1) / chunk + 1) * chunk);
    }
    const auto wasPacked = std::exchange(frame.packed, frame.vertices.capacity < bytes);
    if (wasPacked || frame.packed) frame.meshRevisions.clear();
    if (frame.packed) {
        // Under pressure, use the space available in this frame for essential
        // overlays first. Keep the independent paint order when recording.
        VkDeviceSize criticalBytes{}, visibleBytes{};
        for (const auto& draw : draws) {
            visibleBytes += draw.vertices.size_bytes();
            if (draw.safetyCritical) criticalBytes += draw.vertices.size_bytes();
        }
        const auto previous = frame.vertices.capacity;
        if (previous < visibleBytes && !allocate(visibleBytes)) {
            // The frame fence has completed. Its old allocation is safe to
            // release, and must not block admission for the replacement.
            frame.vertices.reset();
            if (!allocate(visibleBytes) &&
                !(criticalBytes && allocate(std::max(criticalBytes, previous), Priority::criticalOverlay)) &&
                !(criticalBytes && allocate(criticalBytes, Priority::criticalOverlay)) && previous) {
                allocate(previous, Priority::criticalOverlay);
            }
        }
        frame.packedOffsets.clear();
        std::uint32_t used{};
        for (const bool critical : {true, false}) {
            for (const auto& draw : draws) {
                if (draw.safetyCritical != critical) continue;
                if ((static_cast<VkDeviceSize>(used) + draw.vertexCount) * sizeof(Vertex) >
                    frame.vertices.capacity) continue;
                frame.packedOffsets.emplace(draw.id, used);
                used += draw.vertexCount;
            }
        }
    }
    const SymbolAtlas unusedPalette;
    std::uint64_t written{};
    // Admit safety-critical raster textures first. Their paint order remains unchanged.
    for (auto it = draws.rbegin(); it != draws.rend(); ++it) {
        const auto& draw = *it;
        const auto start = overlayVertexStart(frame, draw);
        if (!start) {
            layer.limited.push_back(draw.id);
            continue;
        }
        const auto offset = static_cast<VkDeviceSize>(*start) * sizeof(Vertex);
        auto& revision = frame.meshRevisions[*start];
        if (revision != draw.meshRevision) {
            std::memcpy(static_cast<std::byte*>(frame.vertices.mapped) + offset,
                        draw.vertices.data(), draw.vertices.size_bytes());
            written += draw.vertices.size_bytes();
            revision = draw.meshRevision;
        }
        if (!draw.image || layer.textures.contains(draw.image.get())) continue;
        const auto& image = *draw.image;
        for (unsigned attempt = 0;; ++attempt) {
            try {
                const auto priority = draw.safetyCritical ? Priority::criticalOverlay : Priority::visibleChart;
                auto texture = createTexture({image.width, image.height}, image.rgba, &unusedPalette, priority);
                texture->overlaySource = draw.image;
                layer.textures.emplace(draw.image.get(), std::move(texture));
                break;
            } catch (const GpuBudgetExceeded&) {
                // A DPI replacement may fit by itself but not alongside the
                // previous texture. Reclaim completed work first, then wait
                // only an older submitted frame if its retirement is blocking
                // admission. Normal frames never take this extra fence wait.
                if (attempt == 0) {
                    releaseCompletedTextures();
                    continue;
                }
                if (attempt == 1 && waitForRetiredTextures()) continue;
                if (draw.safetyCritical && reclaimBasemapGeometry()) continue;
                layer.limited.push_back(draw.id);
                break;
            }
        }
    }
    if (written) {
        ++geometryActivity_.overlayUploads;
        geometryActivity_.overlayVertexUploadBytes += written;
    }
    frame.generation = layer.generation;
    frame.complete = layer.limited.empty();
}

void Renderer::Impl::uploadOverlayImages(VkCommandBuffer commands, const OverlayLayer& layer,
                                         const OverlayFrame& frame) {
    if (frame.generation != layer.generation) return;
    for (const auto& draw : layer.scene.draws()) {
        if (!draw.image || !overlayVertexStart(frame, draw)) continue;
        const auto found = layer.textures.find(draw.image.get());
        if (found == layer.textures.end()) continue;
        auto& texture = *found->second;
        if (texture.uploadSerial == 0) {
            uploadTexture(commands, texture);
            geometryActivity_.overlayImageUploadBytes += draw.image->rgba.size();
        }
        texture.lastUse = serial_;
    }
}

std::size_t Renderer::Impl::recordOverlays(VkCommandBuffer commands, const OverlayLayer& layer,
                                           const OverlayFrame& frame, int width, int height) const {
    const auto objects = layer.scene.draws();
    if (objects.empty() || !frame.vertices.buffer || frame.generation != layer.generation) return 0;
    vkCmdBindPipeline(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline_[VertexFormat::general]);
    constexpr VkDeviceSize offset{};
    vkCmdBindVertexBuffers(commands, 0, 1, &frame.vertices.buffer, &offset);
    auto transform = screenTransform(width, height);
    Point translation{std::numeric_limits<double>::infinity(), 0};
    const Texture* bound = nullptr;
    std::size_t calls{};
    for (std::size_t i = 0; i < objects.size();) {
        const auto& object = objects[i++];
        const auto start = overlayVertexStart(frame, object);
        if (!start) continue;
        const auto* texture = symbolTexture_.get();
        if (object.image) {
            const auto found = layer.textures.find(object.image.get());
            if (found == layer.textures.end()) continue;
            texture = found->second.get();
        }
        if (texture != bound) {
            vkCmdBindDescriptorSets(commands, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_,
                                    0, 1, &texture->descriptor, 0, nullptr);
            bound = texture;
        }
        if (object.translation != translation) {
            translation = object.translation;
            transform.layoutOffset = {static_cast<float>(translation.x), static_cast<float>(translation.y)};
            vkCmdPushConstants(commands, pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(transform), &transform);
        }
        auto count = object.vertexCount;
        while (i < objects.size() && objects[i].image == object.image &&
               objects[i].translation == translation && overlayVertexStart(frame, objects[i]) == *start + count) {
            count += objects[i++].vertexCount;
        }
        vkCmdDraw(commands, count, 1, *start, 0);
        ++calls;
    }
    return calls;
}

} // namespace chart
