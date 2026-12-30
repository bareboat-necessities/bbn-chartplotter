/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "terrain/terrain_engine.hpp"
#include "terrain/terrain_lod.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <iterator>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace chart;
using namespace std::chrono_literals;

constexpr Point screen{640, 360};
constexpr TerrainTileId root{};

void expect(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

class Wake {
public:
    void signal() {
        const std::lock_guard lock(mutex_);
        ++sequence_;
        changed_.notify_all();
    }

    template <class Predicate>
    TerrainFrame until(TerrainEngine& engine, View view, Predicate ready,
                       bool enabled = true, bool warmFallback = false) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        for (;;) {
            std::unique_lock lock(mutex_);
            const auto initial = sequence_;
            lock.unlock();
            auto snapshot = engine.frame(view, screen, enabled, warmFallback);
            if (ready(snapshot)) return snapshot;
            lock.lock();
            if (!changed_.wait_until(lock, deadline, [&] { return sequence_ != initial; })) {
                throw std::runtime_error("Timed out waiting for terrain publication");
            }
        }
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    unsigned sequence_{};
};

class Gate {
public:
    bool wait(std::stop_token stop) {
        std::unique_lock lock(mutex_);
        started_ = true;
        changed_.notify_all();
        return changed_.wait_for(lock, stop, 5s, [&] { return open_; });
    }

    void expectStarted() {
        std::unique_lock lock(mutex_);
        expect(changed_.wait_for(lock, 5s, [&] { return started_; }), "Expected terrain load to start");
    }

    void open() {
        const std::lock_guard lock(mutex_);
        open_ = true;
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable_any changed_;
    bool started_{};
    bool open_{};
};

std::shared_ptr<HeightTile> tile(TerrainTileId id) {
    auto result = std::make_shared<HeightTile>();
    result->id = id;
    result->elevations.fill(-100);
    return result;
}

bool has(const TerrainFrame& frame, TerrainTileId id) {
    return std::ranges::any_of(frame.tiles, [&](const auto& entry) { return entry->id == id; });
}

double splitMetresPerPixel(int zoom) {
    // Invert the overview spacing ramp at the split distance.
    const auto nominal = terrainLodEnd(zoom) / (terrainLodRangeScale * HeightTile::intervals * ReliefStyle{}.lodErrorPixels);
    if (nominal <= 500) return nominal;
    return nominal >= 4000 ? nominal * 2 : 500 * std::pow(nominal / 500, 4.0 / 3.0);
}

void testCdlodBandsAndWrap() {
    const int zoom = 7;
    const auto end = terrainLodEnd(zoom);
    expect(terrainLodEnd(zoom - 1) == 2 * end, "Adjacent CDLOD bands have a geometric ratio of two");
    expect(terrainLodMorphFactor(terrainLodMorphStart * end, zoom) == 0, "Morph factor starts at zero");
    expect(std::abs(terrainLodMorphFactor(0.875 * end, zoom) - 0.5) < 1e-12, "The middle of the morph band is continuous");
    expect(terrainLodMorphFactor(end, zoom) == 1, "The outer range has morphed fully into the parent grid");
    const auto band = (1.0 - terrainLodMorphStart) * end;
    const auto increment = band * 1e-4;
    expect(terrainLodMorphFactor(terrainLodMorphStart * end + increment, zoom) < 4e-8 &&
           1.0 - terrainLodMorphFactor(end - increment, zoom) < 4e-8,
           "The distance morph must approach both steady surfaces with a zero first derivative");
    expect(terrainLodMorphFactor(terrainLodRetainScale * end, zoom) == 1, "A retained tile stays fully morphed");
    expect(terrainLodMorphFactor(0.875 * terrainLodEnd(0), 0) == 0, "The root cannot morph to a missing parent");
    const auto maximumVertexDistance = end * terrainLodRetainScale + std::hypot(1.0, 1.0) * end / terrainLodRangeScale;
    expect(maximumVertexDistance < terrainLodEnd(zoom - 1) * terrainLodMorphStart,
           "Even the far corner of a retained tile cannot reach the parent's morph band");

    const View view{.center = {worldWidth * 0.5, 10}, .metersPerPixel = 0.875 * splitMetresPerPixel(zoom),
                    .rotation = 41, .tilt = 65};
    const auto camera = terrainLodCamera(view);
    const auto east = terrainLodDistance(camera, Point{worldWidth / 2, 10});
    const auto west = terrainLodDistance(camera, Point{-worldWidth / 2, 10});
    expect(std::abs(east - west) < 1e-7, "Both canonical coordinates on the date line need the same distance");
    expect(std::abs(terrainLodMorphFactor(east, zoom) - terrainLodMorphFactor(west, zoom)) < 1e-12,
           "Both canonical coordinates on the date line need the same morph factor");
}

void testProjectedErrorUsesDisplacedParentTriangles() {
    const auto fine = tile({6, 23, 7});
    const auto coarse = tile({5, 11, 3});
    fine->classification.fill(TerrainSurface::water);
    coarse->classification.fill(TerrainSurface::water);
    const auto northwest = terrainTileSample(fine->id, 0, 0);
    const auto step = northwest.y - terrainTileSample(fine->id, 0, 1).y;
    fine->elevations[HeightTile::sampleIndex(1, 1)] = -500;
    coarse->elevations[HeightTile::sampleIndex(17, 16)] = -10;
    coarse->elevations[HeightTile::sampleIndex(16, 17)] = -990;
    const View view{.center = northwest, .metersPerPixel = 50.0, .rotation = 27.0, .tilt = 65.0};
    const ReliefProjection projection(view, screen.y);
    const Point drawable{screen.x * 2.0, screen.y * 2.0};
    const ChartCoordinates coordinates(view, screen, drawable);
    const auto screenY = [&](const HeightTile& surface, int x, int y) {
        return coordinates.screenAtRelief(terrainTileSample(surface.id, x, y),
            surface.elevations[HeightTile::sampleIndex(x, y)], PixelSpace::framebuffer).y;
    };
    const auto actual = screenY(*fine, 1, 1);
    const auto predicted = std::midpoint(screenY(*coarse, 17, 16), screenY(*coarse, 16, 17));
    const auto error = terrainProjectedKnotError(*fine, *coarse, 1, 1, northwest.y, step, projection);
    expect(std::abs(actual - predicted) > 1.0 &&
           std::abs(error * projection.sine / view.metersPerPixel * (drawable.y / screen.y) -
                   std::abs(actual - predicted)) < 1e-6,
           "A raw elevation midpoint can have a visible projected residual under height compression");
}

void testProjectedErrorIncludesEdgesAndPreservesSurfaceTransitions() {
    constexpr int end = HeightTile::intervals;
    const auto fine = tile({9, 511, 255});
    const auto coarse = tile({8, 255, 127});
    fine->classification.fill(TerrainSurface::water);
    coarse->classification.fill(TerrainSurface::water);
    const auto northwest = terrainTileSample(fine->id, 0, 0);
    const auto step = northwest.y - terrainTileSample(fine->id, 0, 1).y;
    const View view{.center = northwest, .metersPerPixel = 40.0, .tilt = 65.0};
    const ReliefProjection projection(view, screen.y);
    const auto error = [&](int x, int y) {
        return terrainProjectedKnotError(*fine, *coarse, x, y, northwest.y, step, projection);
    };

    expect(error(end, end) < 1e-9, "The shared corner at the antimeridian uses the same parent knot");
    for (const auto& [x, y] : {std::pair{end, 3}, std::pair{3, end}, std::pair{end, end}}) {
        const auto sample = HeightTile::sampleIndex(x, y);
        fine->elevations[sample] = -200;
        expect(error(x, y) > 0, "Every final row, column and corner needs to include changed elevations");
        fine->elevations[sample] = HeightTile::noData;
        expect(std::isinf(error(x, y)), "Missing samples prevent a visually equivalent handoff");
        fine->elevations[sample] = -100;
        fine->classification[sample] = TerrainSurface::drying;
        expect(std::isinf(error(x, y)), "A drying boundary must retain the ordinary morph");
        fine->classification[sample] = TerrainSurface::water;
    }
}

std::shared_ptr<HeightTile> deepWater(TerrainTileId id, std::string generation = "ocean") {
    auto result = tile(id);
    result->elevations.fill(-5000);
    result->classification.fill(TerrainSurface::water);
    result->contributions.push_back({.source = "ocean", .generation = std::move(generation), .datum = "test"});
    return result;
}

void testSurfaceApproximationBoundsActualDisplacement(TerrainSurface surface, int base, int slope) {
    constexpr TerrainTileId child{11, 200, 20};
    constexpr TerrainTileId parent{10, 100, 10};
    const auto fine = deepWater(child);
    const auto coarse = deepWater(parent);
    fine->classification.fill(surface);
    coarse->classification.fill(surface);
    for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
        for (int x = -1; x <= HeightTile::intervals + 1; ++x) {
            fine->elevations[HeightTile::sampleIndex(x, y)] =
                static_cast<std::int16_t>(base + slope * (7 * x + 3 * y) + x * y % 13);
            coarse->elevations[HeightTile::sampleIndex(x, y)] =
                static_cast<std::int16_t>(base + 2 * slope * (7 * x + 3 * y) + x * y % 13);
        }
    }
    const auto measured = terrainSurfaceApproximation(*fine, *coarse);
    expect(measured && measured->maximumError > 0 && measured->rmsError > 0 &&
           measured->rmsError <= measured->maximumError,
           "Actual parent triangles have a measured peak and RMS reconstruction residual");
    const auto bounds = terrainTileBounds(child);
    const auto step = (bounds.east - bounds.west) / HeightTile::intervals;
    for (const auto tilt : {0.0, 30.0, 65.0, 78.0}) {
        for (const auto scale : {25.0, 200.0, 2'000.0, 17'000.0, 160'000.0}) {
            const View view{.center = bounds.center(), .metersPerPixel = scale, .rotation = 42.0, .tilt = tilt};
            const ReliefProjection projection(view, screen.y);
            const auto projected = terrainProjectedApproximation(child, *measured, projection);
            for (int y = 0; y <= HeightTile::intervals; ++y) {
                for (int x = 0; x <= HeightTile::intervals; ++x) {
                    const auto exact = terrainProjectedKnotError(*fine, *coarse, x, y, bounds.north, step, projection);
                    expect(exact <= projected.heightError + 1e-8,
                           "Projected error bounds every knot after latitude scaling and nonlinear compression");
                    const auto gradient = [&](const HeightTile& surface, std::size_t index, double spacing) {
                        const auto sampleColumn = static_cast<int>(index % HeightTile::side) - HeightTile::halo;
                        const auto sampleRow = static_cast<int>(index / HeightTile::side) - HeightTile::halo;
                        const auto northing = terrainTileSample(surface.id, sampleColumn, sampleRow).y;
                        const auto displaced = [&](int dx, int dy) {
                            const auto sample = HeightTile::sampleIndex(sampleColumn + dx, sampleRow + dy);
                            return projection.height(surface.elevations[sample], northing - dy * spacing);
                        };
                        return Point{(displaced(1, 0) - displaced(-1, 0)) / (2 * spacing),
                                     (displaced(0, 1) - displaced(0, -1)) / (2 * spacing)};
                    };
                    const auto actual = gradient(*fine, HeightTile::sampleIndex(x, y), step);
                    const auto [a, b] = terrainParentKnotEdge(child, x, y);
                    const auto palette = [=](double elevation) {
                        if (surface == TerrainSurface::land) {
                            return std::lerp(0.40, 0.82, std::clamp(elevation / 5000.0, 0.0, 1.0));
                        }
                        return std::lerp(0.58, 0.36, std::sqrt(std::clamp(-elevation / 80.0, 0.0, 1.0)));
                    };
                    const auto fineAlbedo = palette(fine->elevations[HeightTile::sampleIndex(x, y)]);
                    const auto coarseAlbedo = palette(std::midpoint<double>(coarse->elevations[a], coarse->elevations[b]));
                    expect(std::abs(fineAlbedo - coarseAlbedo) <= projected.albedoError + 1e-9,
                           "The albedo bound contains the strongest-changing shader channel");
                    const auto first = gradient(*coarse, a, 2 * step);
                    const auto second = gradient(*coarse, b, 2 * step);
                    const auto residual = std::hypot(actual.x - std::midpoint(first.x, second.x),
                                                     actual.y - std::midpoint(first.y, second.y));
                    expect(residual <= projected.gradientError + 1e-8, "Gradient bounds include displaced halo samples");
                }
            }
        }
    }
    fine->classification[HeightTile::sampleIndex(-1, 1)] = TerrainSurface::drying;
    expect(!terrainSurfaceApproximation(*fine, *coarse), "A halo classification change preserves coastline shading");
    fine->classification[HeightTile::sampleIndex(-1, 1)] = surface;
    fine->contributions.front().datum = "different datum";
    expect(!terrainSurfaceApproximation(*fine, *coarse), "Different vertical datums prevent approximation");
    fine->contributions.front().datum = coarse->contributions.front().datum;
    fine->elevations[HeightTile::sampleIndex(-1, 1)] = HeightTile::noData;
    expect(!terrainSurfaceApproximation(*fine, *coarse), "An unknown halo prevents a finite bound");
    expect(!terrainSurfaceApproximation(*deepWater(child, "new ocean"), *coarse),
           "Unavailable same-generation detail cannot suppress a new source");
}

void testLimitedSlopeOnExactSubdivision() {
    const auto coarse = deepWater({11, 100, 10});
    const auto fine = deepWater({12, 200, 20});
    // A quadratic sampled on the parent gives identical centered slopes
    // on both grids after linear subdivision. The shader sees a one-metre
    // step beside a plateau at child column 2 and a two-metre step at its
    // parent. Only the former uses the centered slope.
    for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
        for (int x = -1; x <= HeightTile::intervals + 1; ++x) {
            const auto i = HeightTile::sampleIndex(x, y);
            const auto bed = [](int n) { return -256 + n - n * n; };
            coarse->elevations[i] = static_cast<std::int16_t>(bed(x));
            const int left = (x - (x % 2 != 0)) / 2;
            fine->elevations[i] = static_cast<std::int16_t>(std::midpoint(bed(left), bed((x + 1) / 2)));
        }
    }
    const auto measured = terrainSurfaceApproximation(*fine, *coarse);
    const double step = std::ldexp(worldWidth / HeightTile::intervals, -fine->id.zoom);
    expect(measured && measured->maximumError == 0 && measured->maximumSlopeError >= 0.5 / step,
           "An exact height match hid the slope limiter's lighting change");
    // -256 + 0.03 and -257 + 0.03 can subtract to slightly more than
    // one metre in double precision. The decoded texels are 100 cm apart.
    for (auto& tile : {coarse, fine}) tile->residualCentimetres.assign(tile->elevations.size(), 3);
    const auto shifted = terrainSurfaceApproximation(*fine, *coarse);
    expect(shifted && std::abs(shifted->maximumSlopeError - measured->maximumSlopeError) < 1e-10,
           "A uniform three-centimetre offset changed the one-metre slope cutoff");
}

void testTiltedPlanarLandPreservesFeatures() {
    constexpr TerrainTileId child{12, 200, 20};
    constexpr TerrainTileId parent{11, 100, 10};
    const auto coarse = deepWater(parent);
    const auto fine = deepWater(child);
    for (const auto& surface : {coarse, fine}) {
        surface->classification.fill(TerrainSurface::land);
        const auto spacing = surface == coarse ? 2 : 1;
        for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
            for (int x = -1; x <= HeightTile::intervals + 1; ++x) {
                surface->elevations[HeightTile::sampleIndex(x, y)] =
                    static_cast<std::int16_t>(800 + spacing * (10 * x + 5 * y));
            }
        }
    }
    const auto planar = terrainSurfaceApproximation(*fine, *coarse);
    expect(planar && planar->maximumParentSpan >= 20 && planar->maximumSlope > 0 &&
           planar->maximumError == 0 && planar->maximumSlopeError == 0,
           "A tilted plane has no geometric residual even when the parent edge elevation changes");
    const auto sample = HeightTile::sampleIndex(15, 15);
    auto& elevation = fine->elevations[sample];
    const auto originalElevation = elevation;
    for (const auto feature : {-160, 120}) {
        elevation = static_cast<std::int16_t>(originalElevation + feature);
        const auto measured = terrainSurfaceApproximation(*fine, *coarse);
        expect(measured && measured->maximumError == std::abs(feature) && measured->maximumSlopeError > 0,
               "A narrow depression or an isolated peak contributes its full residual to the bound");
    }
    elevation = originalElevation;
    fine->classification[sample] = TerrainSurface::water;
    expect(!terrainSurfaceApproximation(*fine, *coarse), "A class boundary cannot be hidden by a planar fit");
    fine->classification[sample] = TerrainSurface::land;
    elevation = -1;
    expect(!terrainSurfaceApproximation(*fine, *coarse), "The bound cannot cross the land and seabed height curves");
}

void testProjectedErrorCoarsensVerifiedSubtrees(TerrainSurface surface) {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const TerrainTileId sample{9, 256, 256};
    const View view{.center = terrainTileBounds(sample).center(), .metersPerPixel = 100, .tilt = 65};
    std::atomic<std::size_t> requests{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token) {
            ++requests;
            auto product = deepWater(id);
            if (surface == TerrainSurface::land) {
                product->elevations.fill(100);
                product->classification.fill(surface);
            }
            // Do not collapse the worldwide overview, which uses its own
            // terrain generation regardless of the finer available source.
            if (!id.zoom) product->contributions.front().generation = "coarse";
            return product;
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 9,
        .availableWorldResolution = [] { return 50.0; }, .projectedErrorPixels = 0.5,
    });
    const auto settled = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(requests >= 10 && settled.tiles.size() < requests / 2 && settled.tiles.size() > 1,
           "Complete, smooth subtrees can use their verified parents");
    const auto repeated = engine.frame(view, screen, true);
    expect(!repeated.changed && repeated.tiles == settled.tiles,
           "A settled view reuses its projected hierarchy cut");
    engine.setDetailDomains(std::array{sample});
    const auto survey = wake.until(engine, view, [&](const auto& frame) { return has(frame, sample) && !frame.pending; });
    expect(survey.tiles.size() > settled.tiles.size(), "Known regional-source detail is never hidden by a surface bound");
}

void testPersistentCertificatesPreventUnnecessaryLoads() {
    constexpr TerrainTileId detail{10, 510, 509};
    constexpr TerrainTileId intermediate{9, detail.x / 2, detail.y / 2};
    constexpr TerrainTileId coarse{8, intermediate.x / 2, intermediate.y / 2};
    const View view{.center = terrainTileBounds(detail).center(), .metersPerPixel = 15, .tilt = 65};
    const auto reference = deepWater(root);
    auto snapshot = std::make_shared<TerrainErrorCertificates>();
    snapshot->generations[intermediate.zoom] = reference->contributions.front().generation.text();
    snapshot->generations[detail.zoom] = snapshot->generations[intermediate.zoom];
    snapshot->edges.emplace(intermediate, *terrainSurfaceApproximation(*deepWater(intermediate), *deepWater(coarse)));
    snapshot->edges.emplace(detail, *terrainSurfaceApproximation(*deepWater(detail), *deepWater(intermediate)));
    const auto run = [&](const std::shared_ptr<TerrainErrorCertificates>& certificates, bool expectedIntermediateRequest,
                         bool expectedDetailRequest, bool changeGeneration, bool overlappingSource = false) {
        WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
        Wake wake;
        std::atomic<unsigned> detailRequests{};
        std::atomic<unsigned> intermediateRequests{};
        TerrainEngine engine(workers, {
            .load = [&](TerrainTileId id, std::stop_token) {
                if (id == detail) ++detailRequests;
                if (id == intermediate) ++intermediateRequests;
                auto height = deepWater(id);
                if (changeGeneration) height->contributions.front().generation = "replacement";
                return height;
            },
            .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 10,
            .availableWorldResolution = [] { return 50.0; }, .projectedErrorPixels = 0.25,
            .errorCertificates = [&] { return certificates; },
            .certificateEligible = [&](TerrainTileId id) { return !overlappingSource || id != detail; },
        });
        const auto settled = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
        expect(static_cast<bool>(detailRequests.load()) == expectedDetailRequest,
               "Only a complete, generation-compatible subtree can skip the detail load");
        expect(static_cast<bool>(intermediateRequests.load()) == expectedIntermediateRequest,
               "A complete certificate also skips the nonresident intermediate level");
        expect(has(settled, root), "The verified parent retains terrain coverage");
    };
    run(snapshot, false, false, false);
    run(snapshot, true, true, true);
    run(snapshot, true, true, false, true);
    auto cumulative = std::make_shared<TerrainErrorCertificates>(*snapshot);
    const ReliefProjection projection(view, screen.y);
    for (auto& [id, error] : cumulative->edges) {
        const auto base = terrainProjectedApproximation(id, error, projection).gradientError;
        error.maximumSlopeError = 1;
        const auto coefficient = terrainProjectedApproximation(id, error, projection).gradientError - base;
        error.maximumSlopeError = (0.0045 - base) / coefficient;
    }
    // Each individual edge is within the 0.006 entry bound. The combined
    // path exceeds even the 0.008 retaining bound.
    run(cumulative, true, false, false);
    snapshot->edges.erase(detail);
    run(snapshot, true, true, false);
}

void testCdlodSelectsChildQuadrantsIndependently() {
    WorkerPool workers(1);
    Wake wake;
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) { return tile(id); },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 1,
    });
    const auto offset = terrainLodEnd(1) * 0.08;
    const View view{.center = {-offset, offset}, .metersPerPixel = splitMetresPerPixel(1) * 0.999};
    const auto snapshot = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(snapshot.tiles.size() == 2 && has(snapshot, {1, 0, 0}),
           "The observer requests the near quadrant and leaves its siblings to the parent");
}

void testIncrementalAndWrappedCoverage() {
    auto resources = std::make_shared<ResourceManager>();
    WorkerPool workers(4, resources, WorkerPool::CountPolicy::headless);
    Gate east;
    Wake wake;
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token stop) -> std::shared_ptr<const HeightTile> {
            if (id.zoom == 1 && id.x == 1 && !east.wait(stop)) return {};
            return tile(id);
        },
        .wake = [&] { wake.signal(); }, .resources = resources, .maxZoom = 1,
    });
    const View view{.center = {worldWidth * 0.5 - 10.0, 10.0}, .metersPerPixel = 8000.0, .tilt = 65.0};
    const auto partial = wake.until(engine, view, [](const auto& frame) { return has(frame, {1, 0, 0}); });
    east.expectStarted();
    expect(has(partial, root), "A partially refined world must retain its parent");
    expect(!has(partial, {1, 1, 0}), "A slow neighbor cannot hold back a ready child");
    east.open();
    const auto complete = wake.until(engine, view, [](const auto& frame) {
        return has(frame, {1, 1, 0}) && frame.pending == 0;
    });
    expect(has(complete, {1, 0, 0}) && has(complete, root), "The date line needs both canonical tile columns and fallback");
    expect(resources->snapshot().bytes[static_cast<std::size_t>(ResourceKind::relief)] >=
               complete.tiles.size() * sizeof(HeightTile), "Retained height tiles must be charged to the shared budget");
}

void testHysteresisAndPresentationReuse() {
    WorkerPool workers(4, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    std::atomic<unsigned> loaded{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token) { ++loaded; return tile(id); },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 1,
    });
    const auto split = splitMetresPerPixel(1);
    View view{.center = {}, .metersPerPixel = split * 0.95};
    wake.until(engine, view, [](const auto& frame) { return frame.tiles.size() == 5 && !frame.pending; });
    view.metersPerPixel = split * 1.05;
    expect(engine.frame(view, screen, true).tiles.size() == 5, "LOD should stay refined inside the hysteresis band");
    const auto calls = loaded.load();
    view.relief.landExaggeration = 4.0F;
    view.relief.depthExaggeration = 1.0F;
    view.relief.opacity = 0.4F;
    expect(!engine.frame(view, screen, true).changed && calls == loaded.load(), "Presentation changes should reuse tiles");
    view.metersPerPixel = split * 1.12;
    expect(engine.frame(view, screen, true).tiles.size() == 1, "Distant coverage should use the coarse tile");
    view.metersPerPixel = split * 1.05;
    expect(engine.frame(view, screen, true).tiles.size() == 1, "LOD should stay coarse inside the hysteresis band");
    view.metersPerPixel = split * 0.95;
    expect(engine.frame(view, screen, true).tiles.size() == 5 && calls == loaded.load(), "Returning detail should be reusable");
}

void testReplacementAndShutdown() {
    WorkerPool workers(1);
    Wake wake;
    Gate replacement;
    Gate onShutdown;
    std::atomic<unsigned> version{};
    std::atomic<bool> cancelled{};
    const View view{.center = {5000, 5000}, .metersPerPixel = 25.0};
    {
        TerrainEngine engine(workers, {
            .load = [&](TerrainTileId id, std::stop_token stop) -> std::shared_ptr<const HeightTile> {
                const auto current = ++version;
                if (current == 2 && !replacement.wait(stop)) return {};
                if (current == 3 && !onShutdown.wait(stop)) {
                    cancelled = true;
                    return {};
                }
                auto loaded = tile(id);
                loaded->elevations.fill(static_cast<std::int16_t>(current));
                return loaded;
            },
            .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 0,
        });
        wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
        engine.invalidate();
        const auto old = engine.frame(view, screen, true);
        expect(old.tiles.size() == 1 && old.tiles.front()->elevations[0] == 1, "Keep existing coverage during replacement");
        replacement.expectStarted();
        replacement.open();
        wake.until(engine, view, [](const auto& frame) { return frame.changed && !frame.pending; });
        expect(engine.frame(view, screen, true).tiles.front()->elevations[0] == 2, "Publish replacement on completion");
        engine.invalidate();
        expect(engine.frame(view, screen, true).pending == 1, "Final replacement should start");
        onShutdown.expectStarted();
    }
    expect(cancelled, "Shutdown must cancel and join active work");
}

void testStaleResultDoesNotPublish() {
    WorkerPool workers(1);
    Wake wake;
    Gate stale;
    std::atomic<unsigned> version{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token stop) {
            const auto current = ++version;
            if (current == 2) stale.wait(stop);
            // A source can return usable data after noticing cancellation.
            auto loaded = tile(id);
            loaded->elevations.fill(static_cast<std::int16_t>(current));
            return loaded;
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 0,
    });
    const View view{.center = {}};
    wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    engine.invalidate();
    expect(engine.frame(view, screen, true).pending == 1, "Expected the second source generation to load");
    stale.expectStarted();
    engine.invalidate();
    wake.until(engine, view, [](const auto& frame) {
        expect(has(frame, root), "A stale completion cannot remove the visible parent");
        const auto version = frame.tiles.front()->elevations[0];
        expect(version != 2, "A completion from the invalidated generation cannot become visible");
        return version == 3 && !frame.pending;
    });
}

void testFastPanCancelsObsoleteWork() {
    WorkerPool workers(1);
    Wake wake;
    Gate oldViewport;
    std::atomic<bool> cancelled{};
    const TerrainTileId from{1, 0, 0};
    const TerrainTileId to{1, 1, 1};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token stop) -> std::shared_ptr<const HeightTile> {
            if (id == from && !oldViewport.wait(stop)) {
                cancelled = stop.stop_requested();
                return {};
            }
            return tile(id);
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 1, .maxPending = 1,
    });
    const View a{.center = terrainTileBounds(from).center(), .metersPerPixel = 1000.0};
    const View b{.center = terrainTileBounds(to).center(), .metersPerPixel = 1000.0};
    wake.until(engine, a, [](const auto& frame) { return has(frame, root) && frame.pending; });
    oldViewport.expectStarted();
    const auto visible = wake.until(engine, b, [&](const auto& frame) {
        expect(has(frame, root), "A viewport jump must retain coarse coverage");
        return has(frame, to) && !frame.pending;
    });
    expect(cancelled && !has(visible, from), "A distant viewport should cancel old work and refine its own surface");
}

void testResolutionAndUnavailableSource() {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const View view{.center = {}, .metersPerPixel = 10.0};
    TerrainEngine coarse(workers, {
        .load = [](TerrainTileId id, std::stop_token) {
            auto coarseTile = tile(id);
            coarseTile->provenance.resolutionMetres = 2'000'000.0F;
            return coarseTile;
        },
        .wake = [&] { wake.signal(); }, .resources = {},
    });
    const auto draft = wake.until(coarse, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(draft.tiles.size() == 1, "Do not subdivide below the source's sample spacing");
    TerrainEngine coastline(workers, {
        .load = [](TerrainTileId id, std::stop_token) {
            auto coastalTile = tile(id);
            coastalTile->provenance.resolutionMetres = 2'000'000.0F;
            coastalTile->classification.fill(TerrainSurface::water);
            coastalTile->classification[HeightTile::sampleIndex(16, 16)] = TerrainSurface::land;
            coastalTile->elevations[HeightTile::sampleIndex(16, 16)] = 100;
            return coastalTile;
        },
        .wake = [&] { wake.signal(); }, .resources = {},
    });
    const auto coast = wake.until(coastline, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(coast.tiles.back()->id.zoom == 1, "Coastal interpolation may use one additional octave below source spacing");
    TerrainEngine failed(workers, {
        .load = [](TerrainTileId id, std::stop_token) -> std::shared_ptr<const HeightTile> {
            if (id == root) return tile(id);
            throw std::runtime_error("Simulated source read error");
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 1,
    });
    const auto fallback = wake.until(failed, view, [](const auto& frame) { return frame.missing && !frame.pending; });
    expect(fallback.tiles.size() == 1 && has(fallback, root), "A source failure must leave fallback coverage available");
}

void testFlatOceanUsesCoarserCoverage() {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const View view{.center = {}, .metersPerPixel = 2000.0, .tilt = 65.0};
    const auto load = [](TerrainTileId id, float error) {
        auto result = tile(id);
        result->provenance.resolutionMetres = 60'000.0F;
        result->classification.fill(TerrainSurface::water);
        if (id.zoom < 4) result->classification[HeightTile::sampleIndex(0, 0)] = TerrainSurface::land;
        result->maximumError = error;
        return result;
    };
    TerrainEngine flat(workers, {
        .load = [&](TerrainTileId id, std::stop_token) { return load(id, 0); },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 5,
    });
    TerrainEngine rough(workers, {
        .load = [&](TerrainTileId id, std::stop_token) { return load(id, 5000); },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 5,
    });
    const auto ready = [](const auto& frame) { return has(frame, root) && !frame.pending; };
    TerrainEngine base(workers, {
        .load = [&](TerrainTileId id, std::stop_token) { return load(id, 5000); },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 5,
        .beyondWorldTier = [](TerrainTileId id) { return id.zoom > 3; },
    });
    const auto limited = wake.until(base, view, ready);
    expect(std::ranges::any_of(limited.tiles, [](const auto& value) { return value->id.zoom == 3; }) &&
           std::ranges::none_of(limited.tiles, [](const auto& value) { return value->id.zoom > 3; }),
           "Low world relief should retain parents and stop at zoom 3");
    const auto coarse = wake.until(flat, view, ready);
    const auto detailed = wake.until(rough, view, ready);
    expect(std::ranges::none_of(coarse.tiles, [](const auto& value) { return value->id.zoom == 5; }) &&
           std::ranges::any_of(detailed.tiles, [](const auto& value) { return value->id.zoom == 5; }),
           "The roughness-based source limit must retain more detail in steep terrain than in smooth water");
}

void testChartSurfaceRefinement() {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const TerrainTileId region{2, 1, 1};
    const View view{.center = terrainTileBounds(region).center(), .metersPerPixel = 1000};
    const auto ready = [](const TerrainFrame& frame) { return has(frame, root) && !frame.pending; };
    bool charted = false;
    std::atomic<int> measurements{};
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) {
            auto product = tile(id);
            product->provenance.resolutionMetres = 2'000'000;
            if (id.zoom == 2) product->classification[HeightTile::sampleIndex(16, 16)] = TerrainSurface::land;
            return product;
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 3,
        .projectedErrorPixels = 0.25,
        .recordErrorCertificate = [&](const auto&, const auto&) { ++measurements; },
        .surfaceDetailZoom = [&](TerrainTileId) { return charted ? 2 : 0; },
    });
    const auto coarse = wake.until(engine, view, ready);
    expect(coarse.tiles.size() == 1, "The coarse height source should initially cap refinement");
    charted = true;
    const auto local = [](TerrainTileId id) { return id.zoom >= 2; };
    engine.invalidateTiles(local);
    const auto detailed = wake.until(engine, view, ready);
    expect(has(detailed, region) && detailed.tiles.front() == coarse.tiles.front() && !measurements,
           "Chart boundaries must refine a coarse DEM without publishing local error to the world cache");
    engine.invalidateTiles(local);
    const auto replacing = engine.frame(view, screen, true);
    expect(replacing.tiles == detailed.tiles && replacing.pending,
           "Updating a chart surface must keep the preceding terrain until its replacement arrives");
    const auto refreshed = wake.until(engine, view, ready);
    expect(refreshed.tiles != detailed.tiles && refreshed.tiles.front() == coarse.tiles.front(),
           "Chart replacement did not selectively reload the affected surface");
    charted = false;
    engine.invalidateTiles(local);
    expect(wake.until(engine, view, ready).tiles == coarse.tiles, "Removing chart detail kept forcing DEM refinement");
}

void testRegionalHierarchyAndSelectiveInvalidation() {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const TerrainTileId anchor{2, 1, 1};
    const TerrainTileId ancestor{1, 0, 0};
    std::array<std::atomic<unsigned>, 4> calls{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token) {
            const auto count = ++calls.at(id.zoom);
            auto product = tile(id);
            product->elevations.fill(static_cast<std::int16_t>(count));
            product->provenance.resolutionMetres = id == anchor ? -1.0F : 2'000'000.0F;
            return product;
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 3,
    });
    const auto ready = [](const auto& frame) { return has(frame, root) && !frame.pending; };
    View view{.center = terrainTileBounds(anchor).center(), .metersPerPixel = 1000.0};
    expect(wake.until(engine, view, ready).tiles.size() == 1, "The global source caps ordinary zoom refinement");
    const std::array anchors{anchor};
    engine.setDetailDomains(anchors);
    view.metersPerPixel = splitMetresPerPixel(2) * 1.2;
    const auto distant = wake.until(engine, view, ready);
    expect(has(distant, ancestor) && !has(distant, anchor), "Availability cannot force detail beyond its CDLOD distance");
    view.metersPerPixel = 1000.0;
    const auto fine = wake.until(engine, view, ready);
    expect(has(fine, ancestor) && has(fine, anchor) && calls[3] != 0,
           "The region can render above and below the acquisition level");
    const auto before = std::array{calls[0].load(), calls[1].load(), calls[2].load(), calls[3].load()};
    engine.invalidateRegions(anchors);
    const auto refreshing = engine.frame(view, screen, true);
    expect(refreshing.tiles == fine.tiles && refreshing.pending, "Refreshing a local generation retains its drawable fallback");
    const auto updated = wake.until(engine, view, [&](const auto& frame) { return ready(frame) && frame.tiles != fine.tiles; });
    expect(calls[0] == before[0] && calls[1] == before[1] + 1 && calls[2] == before[2] + 1 &&
           calls[3] == 2 * before[3] && updated.tiles.size() == fine.tiles.size(),
           "Regional refresh updates the overlapping ancestors and descendants");

}

void testRegionalDetailDecodesWhileParentLoads() {
    WorkerPool workers(3, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    Gate slowParent, detail;
    const TerrainTileId anchor{2, 1, 1};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token stop) -> std::shared_ptr<const HeightTile> {
            if (id.zoom == 1 && !slowParent.wait(stop)) return {};
            if (id == anchor && !detail.wait(stop)) return {};
            return tile(id);
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 2,
    });
    engine.setDetailDomains(std::span(&anchor, 1));
    const View view{.center = terrainTileBounds(anchor).center(), .metersPerPixel = 1000.0};
    expect(engine.frame(view, screen, true).pending >= 3, "Submit the root, parent and known detail independently");
    slowParent.expectStarted();
    detail.expectStarted();
    detail.open();
    const auto frame = wake.until(engine, view, [&](const auto& current) { return has(current, anchor); });
    expect(has(frame, root) && !has(frame, {1, 0, 0}), "Decoded detail and coarse fallback stay available while waiting for a parent");
    slowParent.open();
}

void testRegionalDomainSupportsWrappedBoundary() {
    WorkerPool workers(2, {}, WorkerPool::CountPolicy::headless);
    Wake wake;
    const TerrainTileId anchor{3, 0, 3};
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) {
            auto product = tile(id);
            product->provenance.resolutionMetres = 2'000'000.0F;
            return product;
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 3,
    });
    const std::array anchors{anchor};
    engine.setDetailDomains(anchors);
    const auto box = terrainTileBounds(anchor);
    const View view{.center = {box.west, box.center().y}, .metersPerPixel = 1000.0};
    const auto frame = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(has(frame, anchor) && has(frame, {2, 3, 1}),
           "An exact regional tile needs one-level-coarser support across the visible date line");
    expect(std::ranges::count_if(frame.tiles, [](const auto& entry) { return entry->id.zoom == 3; }) == 1,
           "Source guard tiles must not introduce extra depth beyond the required transition");
}

void testDeferredAdmission() {
    WorkerPool workers(1);
    Gate busy;
    auto occupied = workers.submit(Priority::visibleChart, [&] { busy.wait({}); });
    busy.expectStarted();
    for (unsigned job = 0; job < 20; ++job) workers.post(Priority::visibleChart, [] {});
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) { return tile(id); }, .wake = {}, .resources = {}, .maxZoom = 0,
    });
    const auto deferred = engine.frame(View{.center = {}}, screen, true);
    busy.open();
    occupied.get();
    expect(deferred.tiles.empty() && deferred.pending == 1, "A full chart queue must report deferred terrain work");
}

void testVisibleTerrainWithResidentCharts() {
    constexpr std::size_t mib = 1024 * 1024;
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{
        .cpuBytes = 96 * mib, .temporaryBytes = 32 * mib, .gpuBytes = 64 * mib, .sharedBytes = 96 * mib});
    auto charts = resources->tryReserve(ResourceKind::decodedChart, 54 * mib, Priority::visibleChart);
    auto gpu = resources->tryReserve(ResourceKind::gpuTexture, 32 * mib, Priority::visibleChart);
    expect(charts && gpu, "Could not simulate shared chart and GPU memory");
    WorkerPool workers(2, resources, WorkerPool::CountPolicy::headless);
    Wake wake;
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) { return tile(id); },
        .wake = [&] { wake.signal(); }, .resources = resources, .maxZoom = 1,
    });
    const View view{.center = {}, .metersPerPixel = 8000.0, .tilt = 65.0};
    const auto frame = wake.until(engine, view, [](const auto& frame) {
        return !frame.pending && (frame.resourceLimited || frame.tiles.size() > 1);
    });
    expect(!frame.resourceLimited && has(frame, root) && frame.tiles.size() > 1,
           "Resident charts blocked visible heights despite spare shared memory");
    expect(!resources->tryReserve(ResourceKind::relief, 1, Priority::nearbyChart),
           "Offscreen terrain used the visible allowance");
    expect(!resources->tryReserve(ResourceKind::relief, 2 * mib, Priority::visibleRelief),
           "Visible heightfields took an unbounded share of chart headroom");
    auto fill = resources->tryReserve(ResourceKind::gpuTexture, 10 * mib -
        resources->snapshot().bytes[static_cast<std::size_t>(ResourceKind::relief)], Priority::visibleChart);
    expect(fill && !resources->tryReserve(ResourceKind::relief, 1, Priority::visibleRelief),
           "Visible terrain exceeded the physical memory shared with Vulkan");
}

std::shared_ptr<HeightTile> roughTile(TerrainTileId id) {
    auto result = tile(id);
    result->maximumError = 1000;
    return result;
}

void testTiltedPanKeepsVisibleTiles() {
    constexpr Point window{1920, 1080};
    WorkerPool workers(4, {}, WorkerPool::CountPolicy::headless);
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) { return roughTile(id); },
        .wake = {}, .resources = {}, .maxZoom = 18, .maxPending = 16,
    });
    View view{.center = {-8'200'000, 4'900'000}, .metersPerPixel = 100.0, .tilt = 70.0};
    view.relief.mode = ReliefPresentation::exploration;
    std::set<TerrainTileId> previous;
    for (int step = 0; step < 60; ++step) {
        view.center.x += 6 * view.metersPerPixel;
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        auto frame = engine.frame(view, window, true);
        while (frame.pending) {
            expect(std::chrono::steady_clock::now() < deadline, "Timed out waiting for a tilted view");
            std::this_thread::sleep_for(100us);
            frame = engine.frame(view, window, true);
        }
        std::set<TerrainTileId> current;
        for (const auto& entry : frame.tiles) current.insert(entry->id);
        std::vector<TerrainTileId> changed;
        std::ranges::set_symmetric_difference(previous, current, std::back_inserter(changed));
        // A tile may come or go only off screen, or where it has blended into its parent.
        const auto shown = viewportBounds(view, displayedSize(view, window));
        for (const auto id : step ? changed : std::vector<TerrainTileId>{}) {
            const auto bounds = terrainTileBounds(id);
            if (!bounds.intersects(shown)) continue;
            const Bounds visible{std::max(bounds.west, shown.west), std::max(bounds.south, shown.south),
                                 std::min(bounds.east, shown.east), std::min(bounds.north, shown.north)};
            expect(terrainLodMorphFactor(terrainLodDistance(terrainLodCamera(view), visible), id.zoom) > 0.95,
                   "A tilted pan popped a visible terrain tile");
        }
        previous = std::move(current);
    }
}

void testVisibleDetailUnderPressure() {
    constexpr std::size_t mib = 1024 * 1024;
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{
        .cpuBytes = 200 * mib, .temporaryBytes = 100 * mib, .gpuBytes = 100 * mib});
    WorkerPool workers(4, resources, WorkerPool::CountPolicy::headless);
    Wake wake;
    std::atomic<unsigned> loads{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token) { ++loads; return roughTile(id); },
        .wake = [&] { wake.signal(); }, .resources = resources, .maxZoom = 18,
    });
    const View view{.center = {-8'200'000, 4'900'000}, .metersPerPixel = 100.0, .tilt = 65.0};
    const auto settled = wake.until(engine, view, [](const auto& frame) { return !frame.pending; });
    const auto calls = loads.load();
    const auto expectUnchanged = [&](const char* reason) {
        const auto frame = engine.frame(view, screen, true);
        expect(!frame.changed && !frame.pending && frame.tiles == settled.tiles && loads == calls, reason);
    };

    // Chart preparation fills its working memory, then another job waits for it.
    auto scratch = resources->tryReserve(ResourceKind::preparation, 90 * mib, Priority::visibleChart);
    expect(scratch && resources->snapshot().pressured(), "Could not simulate chart preparation");
    expectUnchanged("Working memory for a chart coarsened the visible terrain");
    std::jthread waiting([&](std::stop_token stop) {
        (void)resources->reserve(ResourceKind::preparation, 50 * mib, stop, Priority::visibleChart);
    });
    while (!resources->snapshot().pending) std::this_thread::yield();
    expectUnchanged("A job waiting for memory coarsened the visible terrain");
    scratch.reset();
    waiting.join();
    const auto cache = resources->tryReserve(ResourceKind::gpuGeometry, 85 * mib, Priority::visibleChart);
    expect(cache && resources->snapshot().pressured(), "Could not simulate a full chart cache");
    expectUnchanged("A full chart cache coarsened the visible terrain");
}

void testVisibleTerrainNearResidentLimit() {
    constexpr std::size_t mib = 1024 * 1024;
    ResourceManager resources({.cpuBytes = 128 * mib, .temporaryBytes = 32 * mib});
    const auto charts = resources.tryReserve(ResourceKind::decodedChart, 93 * mib, Priority::visibleChart);
    expect(charts && !resources.tryReserve(ResourceKind::relief, 1, Priority::nearbyChart),
           "Background relief must not consume the viewport reserve");
    auto terrain = resources.tryReserve(ResourceKind::relief, mib, Priority::visibleRelief);
    expect(terrain && !resources.tryReserve(ResourceKind::relief, 1, Priority::visibleRelief),
           "A heavily occupied chart cache should admit at most 1 MiB of visible heights");
    terrain.reset();
    const auto overlay = resources.tryReserve(ResourceKind::atlas, 2 * mib, Priority::criticalOverlay);
    expect(overlay && !resources.tryReserve(ResourceKind::relief, 1, Priority::visibleRelief),
           "The final resident headroom should remain available to essential work");
}

void testSharedResourceRetry() {
    ResourceBudgets limits;
    limits.cpuBytes = 16 * 1024;
    limits.temporaryBytes = 0;
    auto resources = std::make_shared<ResourceManager>(limits);
    auto chart = resources->tryReserve(ResourceKind::decodedChart, limits.cpuBytes, Priority::visibleChart);
    expect(chart.has_value(), "Expected chart to occupy the shared CPU budget");
    WorkerPool workers(2, resources, WorkerPool::CountPolicy::headless);
    Wake wake;
    TerrainEngine engine(workers, {
        .load = [](TerrainTileId id, std::stop_token) { return tile(id); },
        .wake = [&] { wake.signal(); }, .resources = resources, .maxZoom = 0, .retryDelay = 50ms,
    });
    const View view{.center = {}};
    wake.until(engine, view, [](const auto& frame) { return frame.resourceLimited == 1 && !frame.pending; });
    std::this_thread::sleep_for(55ms);
    const auto retry = engine.frame(view, screen, true);
    expect(retry.pending && retry.resourceLimited == 1, "A pending retry cannot clear the memory warning");
    wake.until(engine, view, [](const auto& frame) { return frame.resourceLimited == 1 && !frame.pending; });
    chart.reset();
    std::this_thread::sleep_for(55ms);
    const auto ready = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; });
    expect(!ready.resourceLimited, "Releasing memory should make a new admission possible");
}

void testWarmFallbackOnlyLoadsRoot() {
    WorkerPool workers(1);
    Wake wake;
    std::atomic<unsigned> roots{};
    std::atomic<Priority> rootPriority{};
    TerrainEngine engine(workers, {
        .load = [&](TerrainTileId id, std::stop_token) {
            if (id == root) {
                ++roots;
                rootPriority = currentJobPriority();
            }
            return tile(id);
        },
        .wake = [&] { wake.signal(); }, .resources = {}, .maxZoom = 1, .maxPending = 1,
    });
    const View view{.center = {}, .metersPerPixel = 8000.0};
    expect(!engine.frame(view, screen, false).pending, "An inactive canvas starts no work without warmup");
    const auto warm = wake.until(engine, view, [](const auto& frame) { return has(frame, root) && !frame.pending; },
                                 false, true);
    expect(warm.tiles.size() == 1 && roots == 1 && rootPriority == Priority::nearbyChart,
           "Warmup admits only coarse coverage at background priority");
    const auto active = engine.frame(view, screen, true);
    expect(active.tiles == warm.tiles && active.pending > 0 && roots == 1,
           "Activation can draw the warmed coverage while it starts refinement");
}

} // namespace

int main() {
    try {
        testCdlodBandsAndWrap();
        testProjectedErrorUsesDisplacedParentTriangles();
        testProjectedErrorIncludesEdgesAndPreservesSurfaceTransitions();
        testSurfaceApproximationBoundsActualDisplacement(TerrainSurface::water, -5000, 1);
        testSurfaceApproximationBoundsActualDisplacement(TerrainSurface::land, 800, 1);
        testSurfaceApproximationBoundsActualDisplacement(TerrainSurface::water, -65, 0);
        testLimitedSlopeOnExactSubdivision();
        testTiltedPlanarLandPreservesFeatures();
        testProjectedErrorCoarsensVerifiedSubtrees(TerrainSurface::water);
        testProjectedErrorCoarsensVerifiedSubtrees(TerrainSurface::land);
        testPersistentCertificatesPreventUnnecessaryLoads();
        testCdlodSelectsChildQuadrantsIndependently();
        testIncrementalAndWrappedCoverage();
        testHysteresisAndPresentationReuse();
        testReplacementAndShutdown();
        testStaleResultDoesNotPublish();
        testFastPanCancelsObsoleteWork();
        testResolutionAndUnavailableSource();
        testFlatOceanUsesCoarserCoverage();
        testChartSurfaceRefinement();
        testRegionalHierarchyAndSelectiveInvalidation();
        testRegionalDomainSupportsWrappedBoundary();
        testRegionalDetailDecodesWhileParentLoads();
        testDeferredAdmission();
        testVisibleTerrainWithResidentCharts();
        testTiltedPanKeepsVisibleTiles();
        testVisibleDetailUnderPressure();
        testVisibleTerrainNearResidentLimit();
        testSharedResourceRetry();
        testWarmFallbackOnlyLoadsRoot();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
