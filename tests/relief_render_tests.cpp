/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/cache.hpp"
#include "charts/basemap_runtime.hpp"
#include "charts/chart_plan.hpp"
#include "charts/charts.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/world_coastline.hpp"
#include "core/navigation.hpp"
#include "portrayal/palette.hpp"
#include "render/renderer.hpp"
#include "scheduler/resource_manager.hpp"
#include "terrain/height_tile.hpp"
#include "terrain/terrain_lod.hpp"

#include <SDL.h>
#include <SDL_vulkan.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <numbers>
#include <set>
#include <stdexcept>
#include <utility>

namespace {

// Redirect application allocations in this executable only. The Vulkan driver
// remains active for validation and for every allocation outside the fault.
VkResult injectedAllocationResult = VK_SUCCESS;
unsigned injectedAllocationCalls = 0;
unsigned driverAllocations = 0;
std::map<VkDeviceMemory, VkDeviceSize> driverMemory;
bool holdQueriedFences = false;

} // namespace

extern "C" VKAPI_ATTR VkResult VKAPI_CALL __real_vkAllocateMemory(
    VkDevice, const VkMemoryAllocateInfo*, const VkAllocationCallbacks*, VkDeviceMemory*);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkAllocateMemory(
    VkDevice device, const VkMemoryAllocateInfo* info, const VkAllocationCallbacks* allocator, VkDeviceMemory* memory) {
    if (injectedAllocationResult != VK_SUCCESS) {
        ++injectedAllocationCalls;
        return injectedAllocationResult;
    }
    const auto result = __real_vkAllocateMemory(device, info, allocator, memory);
    if (result == VK_SUCCESS) {
        ++driverAllocations;
        driverMemory[*memory] = info->allocationSize;
    }
    return result;
}

extern "C" VKAPI_ATTR void VKAPI_CALL __real_vkFreeMemory(VkDevice, VkDeviceMemory, const VkAllocationCallbacks*);
extern "C" VKAPI_ATTR void VKAPI_CALL __wrap_vkFreeMemory(
    VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks* allocator) {
    driverMemory.erase(memory);
    __real_vkFreeMemory(device, memory, allocator);
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL __real_vkGetFenceStatus(VkDevice, VkFence);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkGetFenceStatus(VkDevice device, VkFence fence) {
    return holdQueriedFences ? VK_NOT_READY : __real_vkGetFenceStatus(device, fence);
}

namespace {

struct HoldQueriedFences {
    HoldQueriedFences() { holdQueriedFences = true; }
    ~HoldQueriedFences() { holdQueriedFences = false; }
};

constexpr int width = 640;
constexpr int height = 400;

constexpr auto areaColor = chart::color(32, 64, 96);
constexpr auto labelColor = chart::color(250, 0, 250);
constexpr auto soundingColor = chart::color(0, 250, 250);
constexpr auto otherSymbolColor = chart::color(250, 110, 0);
constexpr auto firstBuoyColor = chart::color(200, 0, 40);
constexpr auto secondBuoyColor = chart::color(40, 200, 0);
constexpr auto separateBuoyColor = chart::color(0, 40, 200);

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Video {
    Video() {
        if (SDL_Init(SDL_INIT_VIDEO) != 0) throw std::runtime_error(SDL_GetError());
    }
    ~Video() { SDL_Quit(); }
};

std::array<chart::Point, 6> triangles(chart::Bounds bounds) {
    const chart::Point southwest{bounds.west, bounds.south}, southeast{bounds.east, bounds.south};
    const chart::Point northwest{bounds.west, bounds.north}, northeast{bounds.east, bounds.north};
    return {southwest, southeast, northeast, southwest, northeast, northwest};
}

void addMarker(chart::Tile& tile, chart::Point anchor, std::uint32_t color,
               std::optional<chart::ReliefKind> relief = std::nullopt) {
    tile.bounds.include(anchor);
    const auto first = static_cast<std::uint32_t>(tile.vertices.size());
    for (const auto offset : triangles({-12, -9, 12, 9})) {
        tile.vertices.push_back({static_cast<float>(anchor.x), static_cast<float>(anchor.y),
                                 static_cast<float>(offset.x), static_cast<float>(offset.y), color, 0.5F, 0.5F});
    }
    if (relief) tile.reliefRanges.push_back({*relief, first, 6});
}

chart::Chart testChart() {
    auto atlas = std::make_shared<chart::SymbolAtlas>();
    atlas->width = atlas->height = 1;
    atlas->rgba = {255, 255, 255, 255};
    atlas->background = chart::color(40, 45, 50);
    chart::Chart fixture;
    fixture.atlas = std::move(atlas);
    fixture.bounds = {-10000, -10000, 10000, 10000};
    chart::Tile area;
    area.bounds = fixture.bounds;
    for (const auto point : triangles(area.bounds)) {
        area.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
    }
    area.reliefRanges.push_back({chart::ReliefKind::area, 0, 6});
    fixture.tiles.push_back(std::move(area));

    chart::Tile symbols;
    symbols.order = 10;
    const auto addReliefMarker = [&](chart::Point anchor, std::uint32_t ink, chart::ReliefKind tag) {
        const auto first = static_cast<std::uint32_t>(symbols.vertices.size());
        addMarker(symbols, anchor, ink, tag);
        const auto count = static_cast<std::uint32_t>(symbols.vertices.size()) - first;
        const auto name = tag == chart::ReliefKind::geographicLabel;
        const auto kind = name ? chart::LayoutKind::name : chart::LayoutKind::symbol;
        const auto category = name ? chart::VisibilityClass::geographic : chart::VisibilityClass::localMark;
        symbols.markLayout({first + 1, first, count, 0, kind, false, {.category = category}});
    };
    addReliefMarker({0, 300}, labelColor, chart::ReliefKind::geographicLabel);
    addMarker(symbols, {250, -130}, soundingColor);
    addMarker(symbols, {-130, 155}, otherSymbolColor);
    addReliefMarker({-280, 0}, firstBuoyColor, chart::ReliefKind::buoy);
    addReliefMarker({-245, 0}, secondBuoyColor, chart::ReliefKind::buoy);
    addReliefMarker({130, 0}, separateBuoyColor, chart::ReliefKind::buoy);
    fixture.tiles.push_back(std::move(symbols));
    return fixture;
}

std::shared_ptr<chart::HeightTile> uniformHeightTile(std::int16_t elevation, chart::TerrainSurface material) {
    auto tile = std::make_shared<chart::HeightTile>();
    tile->elevations.fill(elevation);
    tile->classification.fill(material);
    return tile;
}

chart::Raster snapshot(chart::Renderer& renderer, chart::View view) {
    renderer.requestSnapshot();
    for (int attempt = 0; attempt < 50; ++attempt) {
        SDL_PumpEvents();
        if (renderer.draw(view)) {
            if (auto raster = renderer.takeSnapshot()) return std::move(*raster);
        }
        SDL_Delay(10);
    }
    throw std::runtime_error("Relief renderer did not produce a snapshot");
}

std::uint32_t pixel(const chart::Raster& image, int x, int y) {
    const auto index = (static_cast<std::size_t>(y) * image.width + x) * 4;
    return chart::color(image.rgba[index], image.rgba[index + 1], image.rgba[index + 2]);
}

bool hasColor(const chart::Raster& image, std::uint32_t color) {
    for (std::size_t index = 0; index < image.rgba.size(); index += 4) {
        if (chart::color(image.rgba[index], image.rgba[index + 1], image.rgba[index + 2]) == color) return true;
    }
    return false;
}

void testBasemapComposition(chart::Renderer& renderer) {
    using namespace chart;
    constexpr View view{{}, 1};
    constexpr auto land = color(224, 210, 173);
    constexpr auto water = color(147, 181, 204);
    constexpr auto official = color(68, 136, 67);
    constexpr auto rasterColor = color(180, 80, 39);
    const auto tile = [](Bounds bounds, ChartLayer layer, std::uint32_t ink) {
        Tile result;
        result.bounds = bounds;
        result.layer = layer;
        for (const auto point : triangles(bounds)) {
            result.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, ink});
        }
        return result;
    };
    const auto coarse = std::make_shared<Chart>();
    coarse->bounds = {-350, -220, 350, 220};
    coarse->tiles = {tile(coarse->bounds, ChartLayer::basemapWater, paletteToken(basemapWaterPaletteIndex)),
                     tile(coarse->bounds, ChartLayer::basemapLand, paletteToken(basemapLandPaletteIndex))};
    const auto fine = std::make_shared<Chart>();
    fine->bounds = {-180, -190, 180, 190};
    fine->tiles = {tile(fine->bounds, ChartLayer::basemapWater, paletteToken(basemapWaterPaletteIndex))};
    const auto at = [](const Raster& image, int x, int y = 0) { return pixel(image, width / 2 + x, height / 2 - y); };

    renderer.setActiveCharts({});
    renderer.setTerrainTiles({});
    renderer.setChartDisplay({});
    renderer.setBasemapPalette(ChartPalette::day);
    renderer.setBasemap({{{coarse, false}, {fine, true}}, false});
    const auto mixed = snapshot(renderer, view);
    expect(at(mixed, -250) == land && at(mixed, 0) == water,
           "Opaque refinement water must mask coarse land only inside its partition");

    auto vector = std::make_shared<Chart>();
    vector->bounds = {-140, -120, 140, 120};
    for (const auto bounds : {Bounds{-140, -120, -50, 120}, Bounds{50, -120, 140, 120},
                              Bounds{-50, -120, 50, -40}, Bounds{-50, 40, 50, 120}}) {
        vector->tiles.push_back(tile(bounds, ChartLayer::coverage, official));
    }
    renderer.addChart(vector);
    const std::array<const Chart*, 1> vectorOnly{vector.get()};
    renderer.setActiveCharts(vectorOnly);
    const auto covered = snapshot(renderer, view);
    expect(at(covered, -90) == official && at(covered, 0) == water,
           "Exact ENC coverage and its hole must take precedence over the basemap");

    auto raster = std::make_shared<Chart>();
    raster->bounds = {-100, -30, 100, 30};
    auto rasterPage = std::make_shared<ChartRasterPage>();
    rasterPage->raster = {raster->bounds, 4, 1,
        {180, 80, 39, 0, 180, 80, 39, 0, 180, 80, 39, 255, 180, 80, 39, 255}};
    raster->rasterPage = std::move(rasterPage);
    renderer.addChart(raster);
    const std::array<const Chart*, 2> combined{raster.get(), vector.get()};
    renderer.setActiveCharts(combined);
    const auto composite = snapshot(renderer, view);
    expect(at(composite, 27) == rasterColor && at(composite, -27) == water && at(composite, 80) == official,
           "Raster alpha coverage must expose the basemap, with exact ENC coverage above both");
    renderer.removeChart(*raster);
    renderer.removeChart(*vector);

    auto tooLarge = std::make_shared<Chart>(*fine);
    tooLarge->tiles.push_back(tile(tooLarge->bounds, ChartLayer::basemapLand, paletteToken(basemapLandPaletteIndex)));
    tooLarge->tiles.back().vertices.resize(24'000);
    renderer.setBasemap({{{coarse, false}, {tooLarge, true}}, true});
    const auto allocations = injectedAllocationCalls;
    injectedAllocationResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const auto partial = snapshot(renderer, view);
    injectedAllocationResult = VK_SUCCESS;
    expect(injectedAllocationCalls > allocations && !renderer.basemapViewReady() && at(partial, 0) == land,
           "A rejected land upload must retain old land instead of revealing incomplete refinement water");

    renderer.setBasemap({{{coarse, false}, {fine, true}}, true});
    const auto shore = uniformHeightTile(0, TerrainSurface::water);
    for (int y = 0; y <= shore->intervals; ++y) {
        for (int x = shore->intervals / 2 + 1; x <= shore->intervals; ++x) {
            shore->classification[shore->sampleIndex(x, y)] = TerrainSurface::land;
        }
    }
    View steep{{}, 1, 0, 70};
    steep.relief.showWater = false;
    renderer.setTerrainTiles({shore});
    const auto relief = snapshot(renderer, steep);
    expect(at(relief, -100) == water && at(relief, 100) != water && renderer.basemapViewReady(),
           "Basemap must remain visible where the terrain material is hidden");
    renderer.setTerrainTiles({});
    renderer.setBasemap({});
    renderer.setBasemapPalette(ChartPalette::night);
    renderer.setBasemap({{{coarse, false}, {fine, true}}, true});
    const auto night = snapshot(renderer, view);
    expect(at(night, 0) == color(14, 24, 37) && at(night, -250) == color(53, 42, 27),
           "A palette changed without coverage must appear when prepared geometry returns");
    renderer.setBasemap({});
    renderer.setBasemapPalette(ChartPalette::day);
}

void testBasemapGpuPressure() {
    using namespace chart;
    constexpr std::size_t mib = 1U << 20;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Basemap GPU pressure test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    ResourceBudgets budgets;
    budgets.gpuBytes = 48 * mib;
    const auto resources = std::make_shared<ResourceManager>(budgets);
    Renderer renderer(window.get(), {.samples = 1, .resources = resources});
    const auto mesh = [](View view, ChartLayer layer, std::uint32_t ink, std::size_t vertices) {
        auto result = std::make_shared<Chart>();
        const auto center = view.center;
        result->bounds = {center.x - 70, center.y - 60, center.x + 70, center.y + 60};
        auto& tile = result->tiles.emplace_back();
        tile.bounds = result->bounds;
        tile.layer = layer;
        tile.origin = center;
        tile.vertices.resize(vertices);
        for (const auto point : triangles({-70, -60, 70, 60})) {
            tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, ink});
        }
        return result;
    };
    const View first{{0, 0}, 1};
    const View second{{3000, 0}, 1};
    constexpr auto basemapInk = color(192, 177, 143);
    constexpr auto chartInk = color(92, 113, 155);
    const auto original = mesh(first, ChartLayer::basemapLand, basemapInk, 219'999);
    const auto replacement = mesh(second, ChartLayer::basemapLand, basemapInk, 219'999);
    renderer.setBasemap({{{original, true}}, true});
    expect(pixel(snapshot(renderer, first), width / 2, height / 2) == basemapInk,
           "GPU pressure fixture did not admit the first basemap");
    renderer.setBasemap({{{original, false}, {replacement, true}}, true});
    snapshot(renderer, second);
    expect(!renderer.basemapViewReady() && renderer.visibilityReport().resourceLimitedBasemapPages == 1,
           "The old GPU allocation must still occupy the budget before its fence is processed");
    expect(renderer.basemapUploadMayRetry(), "A completed offscreen basemap allocation did not wake the idle retry");
    expect(pixel(snapshot(renderer, second), width / 2, height / 2) == basemapInk && renderer.basemapViewReady(),
           "The recycled GPU allocation did not admit the replacement basemap");

    const auto official = mesh(second, ChartLayer::coverage, chartInk, 108'000);
    const auto current = resources->snapshot();
    auto pressure = resources->tryReserve(ResourceKind::gpuOther, current.budget.gpuBytes - current.gpuBytes - mib,
                                          Priority::criticalOverlay);
    expect(pressure.has_value(), "Could not leave less GPU capacity than the official chart needs");
    renderer.addChart(official);
    const std::array<const Chart*, 1> active{official.get()};
    renderer.setActiveCharts(active);
    const auto image = snapshot(renderer, second);
    expect(pixel(image, width / 2, height / 2) == chartInk && renderer.visibilityReport().resourceLimitedTiles == 0,
           "Resident basemap geometry blocked an official chart under GPU pressure");
    expect(renderer.visibilityReport().basemapGpuBytes == 0,
           "The optional basemap must defer residency while it would displace official geometry");
    renderer.removeChart(*official);
}

void testScreenOverlayAntialiasing(chart::Renderer& renderer) {
    using namespace chart;
    const View view{{0, 0}, 2, 0, 0};
    const auto before = snapshot(renderer, view);
    OverlayScreenPath ring;
    ring.closed = true;
    for (int i = 0; i < 32; ++i) {
        const auto angle = i * 2 * std::numbers::pi / 32;
        ring.points.push_back({320 + 13 * std::cos(angle), 200 + 13 * std::sin(angle)});
    }
    auto disc = ring;
    for (auto& point : disc.points) point.x += 100;
    const OverlayPolicy ui{.pickable = false, .zOrder = 200};
    renderer.applyUiBatch({{
        {803, disc, {color(69, 211, 147), color(69, 211, 147), 2}, ui},
        {801, ring, {color(255, 255, 255), 0, 2}, ui},
        {802, OverlayAnnotation{{40, 85}, "NOAA ENC notes — 15 px", true, 260},
            {color(255, 255, 255), 0, 1, 15}, ui}
    }, {}});
    const auto image = snapshot(renderer, view);
    const auto colors = [&](Bounds bounds) {
        std::set<std::uint32_t> values;
        for (int y = static_cast<int>(bounds.south); y < bounds.north; ++y) {
            for (int x = static_cast<int>(bounds.west); x < bounds.east; ++x) values.insert(pixel(image, x, y));
        }
        return values.size();
    };
    // This fixture uses one Vulkan sample. Curves and glyphs must retain real
    // grayscale coverage even when relief or --msaa 1 disables chart MSAA.
    expect(colors({303, 183, 337, 217}) > 16,
           "Screen reticle lost antialiasing with one Vulkan sample");
    expect(colors({403, 183, 437, 217}) > 16,
           "Filled screen disc lost antialiasing with one Vulkan sample");
    expect(pixel(image, 420, 200) == color(69, 211, 147), "Filled screen disc changed color");
    expect(colors({39, 70, 300, 100}) > 16,
           "Screen text lost its full grayscale coverage in the Vulkan pass");
    expect(renderer.pickOverlays({320, 200}, 20).empty(), "UI masks became pickable chart objects");
    snapshot(renderer, view); // Warm the other frame's persistent vertex buffer.
    const auto warm = renderer.geometryActivity();
    const auto generation = renderer.visibilityReport().uiGeneration;
    expect(generation && renderer.visibilityReport().uiElements == 3, "UI layer was not reported");
    const auto moved = snapshot(renderer, {{9000, 16000}, 10, 37, 76});
    expect(moved.rgba == image.rgba, "Camera orientation changed the fixed UI mask or its sampling");
    const auto stable = renderer.geometryActivity();
    expect(renderer.visibilityReport().uiGeneration == generation, "Camera move reprojected the UI layer");
    expect(stable.overlayRebuiltMeshes == warm.overlayRebuiltMeshes &&
           stable.overlayVertexUploadBytes == warm.overlayVertexUploadBytes &&
           stable.overlayImageUploadBytes == warm.overlayImageUploadBytes,
           "A camera move rerasterized or uploaded the fixed UI masks");
    renderer.applyUiBatch({{}, {801, 802, 803}});
    expect(snapshot(renderer, view).rgba == before.rgba, "Removing UI masks did not restore the chart");
}

void testGeographicStrokeAntialiasing(chart::Renderer& renderer) {
    using namespace chart;
    // This renderer has one Vulkan sample, so the stroke must smooth itself.
    constexpr auto ink = color(255, 222, 43);
    constexpr double strokeWidth = 7;
    for (const double longitude : {0., 180.}) {
        const View view{mercator(longitude, 0), 2};
        const auto before = snapshot(renderer, view);
        const auto geo = [&](Point pixels) {
            const auto place = toGeographic({pixels.x * view.metersPerPixel, -pixels.y * view.metersPerPixel});
            return GeoPoint{longitude + place.longitude, place.latitude};
        };
        const auto distance = [](std::span<const Point> path, bool closed, Point point) {
            auto nearest = std::numeric_limits<double>::infinity();
            for (std::size_t i = closed ? 0 : 1; i < path.size(); ++i) {
                const auto a = path[i ? i - 1 : path.size() - 1], b = path[i];
                const Point along{b.x - a.x, b.y - a.y};
                const auto part = std::clamp(((point.x - a.x) * along.x + (point.y - a.y) * along.y) /
                                                 (along.x * along.x + along.y * along.y), 0., 1.);
                nearest = std::min(nearest, std::hypot(point.x - a.x - part * along.x, point.y - a.y - part * along.y));
            }
            return nearest;
        };
        const auto check = [&](const Raster& image, std::span<const Point> path, bool closed, double opacity) {
            int solid{}, blended{};
            for (int y = 0; y < height; ++y) {
                for (int x = 0; x < width; ++x) {
                    const Point center{x + .5 - width * .5, y + .5 - height * .5};
                    // The ends are cut square.
                    if (!closed && (center.x < path.front().x + 5 || center.x > path.back().x - 5)) continue;
                    const auto coverage = std::clamp(strokeWidth / 2 + .5 - distance(path, closed, center), 0., 1.);
                    // The outside of a corner is sharp instead of round.
                    if (closed && coverage < 1 && std::ranges::any_of(path, [&](Point corner) {
                            return std::hypot(center.x - corner.x, center.y - corner.y) < 6;
                        })) continue;
                    const auto below = pixel(before, x, y), drawn = pixel(image, x, y);
                    for (const int shift : {0, 8, 16}) {
                        const double from = (below >> shift) & 255U, to = (ink >> shift) & 255U;
                        const auto expected = std::lerp(from, to, coverage * opacity);
                        const auto tolerance = coverage > 0 && coverage < 1 ? 25 : 2;
                        expect(std::abs(((drawn >> shift) & 255U) - expected) <= tolerance,
                               "A chart overlay stroke has a stepped edge, a gap or a doubled joint");
                    }
                    solid += coverage == 1;
                    blended += coverage > .2 && coverage < .8 && drawn != below && drawn != ink;
                }
            }
            expect(solid > 500 && blended > 100, "A chart overlay stroke lost its core or its smooth edge");
        };
        const std::vector<Point> path{{-180, 40}, {-90, 12}, {0, 3}, {70, 9}, {150, 41}};
        std::vector<GeoPoint> whole;
        for (const auto point : path) whole.push_back(geo(point));
        const OverlayPaths pieces{{{whole[0], whole[1], whole[2]}, {whole[2], whole[3]}, {whole[3], whole[4]}}};
        for (const double opacity : {1., .5}) {
            const OverlayStyle style{ink, 0, strokeWidth, 14, opacity};
            renderer.applyOverlayBatch({{{805, OverlayPaths{{whole}}, style, {.pickable = false}}}, {}});
            const auto single = snapshot(renderer, view);
            check(single, path, false, opacity);
            // Pieces of one path must join as if the path were whole.
            renderer.applyOverlayBatch({{{805, pieces, style, {.pickable = false}}}, {}});
            check(snapshot(renderer, view), path, false, opacity);
        }
        std::vector<Point> hexagon;
        std::vector<GeoPoint> ring;
        for (int i = 0; i < 6; ++i) {
            const auto angle = (i + .2) * std::numbers::pi / 3;
            hexagon.push_back({90 * std::cos(angle), 90 * std::sin(angle)});
            ring.push_back(geo(hexagon.back()));
        }
        for (const bool repeated : {false, true}) {
            if (repeated) ring.push_back(ring.front());
            renderer.applyOverlayBatch({{{805, OverlayPolygon{{ring}}, {ink, 0, strokeWidth}, {.pickable = false}}}, {}});
            check(snapshot(renderer, view), hexagon, true, 1);
        }
        // A sharp turn has a filled corner and no long spike.
        const std::array<Point, 3> sharp{{{-100, -30}, {40, 0}, {-100, 30}}};
        renderer.applyOverlayBatch({{{805, OverlayPaths{{{geo(sharp[0]), geo(sharp[1]), geo(sharp[2])}}},
                                      {ink, 0, strokeWidth}, {.pickable = false}}}, {}});
        const auto turn = snapshot(renderer, view);
        expect(pixel(turn, width / 2 + 38, height / 2) == ink &&
                   pixel(turn, width / 2 + 46, height / 2) == pixel(before, width / 2 + 46, height / 2),
               "A sharp turn lost its corner or grew a spike");
        // A repeated point where two pieces meet does not break their joint.
        const std::array<Point, 3> bend{{{-100, 40}, {0, -20}, {100, 40}}};
        const auto a = geo(bend[0]), b = geo(bend[1]), c = geo(bend[2]);
        const OverlayStyle style{ink, 0, 15};
        renderer.applyOverlayBatch({{{805, OverlayPaths{{{a, b, c}}}, style, {.pickable = false}}}, {}});
        const auto joined = snapshot(renderer, view);
        renderer.applyOverlayBatch({{{805, OverlayPaths{{{a, b, b}, {b, b, c}}}, style, {.pickable = false}}}, {}});
        const auto repeated = snapshot(renderer, view);
        for (std::size_t i = 0; i < joined.rgba.size(); ++i) {
            expect(std::abs(joined.rgba[i] - repeated.rgba[i]) <= 2, "A repeated point broke a stroke's joint");
        }
        renderer.applyOverlayBatch({{}, {805}});
        expect(snapshot(renderer, view).rgba == before.rgba, "Removing the stroke did not restore the chart");
    }
    // In a view of the whole world, the next piece can start at the other side
    // of the screen. The end of this piece then stays whole.
    const View world{{}, worldWidth / width};
    const auto geo = [&](Point pixels) {
        const auto place = toGeographic({0, (height * .5 - pixels.y) * world.metersPerPixel});
        return GeoPoint{(pixels.x / width - .5) * 360, place.latitude};
    };
    renderer.applyOverlayBatch({{{805, OverlayPaths{{{geo({600, 180}), geo({640, 200})}, {geo({640, 200}), geo({660, 280})}}},
                                  {ink, 0, 15}, {.pickable = false}}}, {}});
    const auto split = snapshot(renderer, world);
    expect(pixel(split, 0, 203) == ink && pixel(split, 636, 204) == ink,
           "A stroke was trimmed for a piece on the other side of the screen");
    renderer.applyOverlayBatch({{}, {805}});
}

void testRoundedBoxAntialiasing(chart::Renderer& renderer) {
    using namespace chart;
    const View view{{0, 0}, 2};
    const auto before = snapshot(renderer, view);
    constexpr auto rim = color(255, 204, 86), fill = color(20, 92, 67);
    const Bounds box{260, 176, 380, 224};
    const OverlayScreenPath path{{{box.west, box.south}, {box.east, box.south},
                                  {box.east, box.north}, {box.west, box.north}}, true, 6};
    for (const int border : {1, 3}) {
        renderer.applyUiBatch({{{803, path, {rim, fill, static_cast<double>(border)}, {.pickable = false}}}, {}});
        const auto image = snapshot(renderer, view);
        const int x0 = 260, x1 = 379, y0 = 176, y1 = 223;
        for (int i = 0; i < 5; ++i) {
            const auto expected = [&](int x, int y) {
                return i == 0 ? pixel(before, x, y) : i <= border ? rim : fill;
            };
            // Straight sides stay sharp, with the border inside the box.
            const std::array sides{std::pair{320, y0 + i - 1}, std::pair{320, y1 - i + 1},
                                   std::pair{x0 + i - 1, 200}, std::pair{x1 - i + 1, 200}};
            for (const auto& [x, y] : sides) {
                expect(pixel(image, x, y) == expected(x, y), "Rounded box blurred or moved a straight side");
            }
        }
        // This renderer has one Vulkan sample, so any blended color comes
        // from the shape itself. All four corners must have the same coverage.
        std::set<std::uint32_t> blended;
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                const auto ink = pixel(image, x0 + x, y0 + y);
                if (ink != rim && ink != fill && ink != pixel(before, x0 + x, y0 + y)) blended.insert(ink);
                for (const auto other : {pixel(image, x1 - x, y0 + y), pixel(image, x0 + x, y1 - y),
                                         pixel(image, x1 - x, y1 - y)}) {
                    for (int shift : {0, 8, 16}) {
                        const int a = (ink >> shift) & 255U, b = (other >> shift) & 255U;
                        expect(std::abs(a - b) <= 3, "Rounded corners are not symmetric");
                    }
                }
            }
        }
        expect(blended.size() >= 6, "Rounded corners lost antialiasing with one Vulkan sample");
        expect(pixel(image, x0, y0) == pixel(before, x0, y0), "Rounded corner was painted square");
    }
    // A mark over the box covers its top right corner and nothing outside it.
    constexpr auto red = color(235, 79, 74);
    auto marked = path;
    marked.cornerMark = 16;
    renderer.applyUiBatch({{{803, path, {rim, fill, 1}, {.pickable = false}}}, {}});
    const auto plain = snapshot(renderer, view);
    renderer.applyUiBatch({{{804, marked, {red, red, 0}, {.pickable = false, .zOrder = 1}}}, {}});
    const auto image = snapshot(renderer, view);
    std::set<std::uint32_t> diagonal;
    for (int y = 170; y < 230; ++y) {
        for (int x = 254; x < 386; ++x) {
            const auto ink = pixel(image, x, y);
            const auto depth = (379.5 - x) + (y - 175.5); // Pixel center from the square corner.
            const bool inside = x < 380 && y >= 176;
            if (!inside || depth > 17.5) {
                expect(ink == pixel(plain, x, y), "Corner mark painted outside its triangle");
            } else if (depth > 8 && depth < 14.5) {
                expect(ink == red, "Corner mark is not solid");
            } else if (depth >= 14.5 && ink != red && ink != pixel(plain, x, y)) {
                diagonal.insert(ink);
            }
        }
    }
    expect(pixel(image, 379, 176) == pixel(before, 379, 176), "Corner mark squared off the rounded corner");
    expect(!diagonal.empty(), "Corner mark has a jagged diagonal with one Vulkan sample");
    renderer.applyUiBatch({{}, {803, 804}});
    expect(snapshot(renderer, view).rgba == before.rgba, "Removing the rounded box did not restore the chart");
}

void testUiIsolation(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 2};
    const auto baseline = snapshot(renderer, view);
    const OverlayScreenPath box{{{300, 180}, {340, 180}, {340, 220}, {300, 220}}, true};
    constexpr auto id = 815;
    constexpr auto mapColor = color(34, 120, 80);
    constexpr auto uiColor = color(32, 70, 135);
    renderer.applyUiBatch({{{id, box, {uiColor, uiColor}, {.pickable = false}}}, {}});
    expect(pixel(snapshot(renderer, view), 320, 200) == uiColor, "UI surface was not drawn");
    const auto generation = renderer.visibilityReport().uiGeneration;
    // Reuse the UI ID with a higher map z-order. Chart edits cannot replace,
    // move or cover the control, and a UI element is never a chart pick.
    renderer.applyOverlayBatch({{{id, box, {mapColor, mapColor}, {.zOrder = 500}}}, {}});
    expect(pixel(snapshot(renderer, view), 320, 200) == uiColor &&
           renderer.visibilityReport().uiGeneration == generation &&
           renderer.pickOverlays({320, 200}).size() == 1, "UI layer shared map order, IDs or hit testing");
    renderer.applyUiBatch({{}, {id}});
    expect(pixel(snapshot(renderer, view), 320, 200) == mapColor, "Removing UI also removed the chart overlay");

    // Failure of a UI mask must not suppress a map hit with the same ID.
    renderer.applyUiBatch({{{id, OverlayAnnotation{{40, 80}, "Object details", true, 300},
        {color(250, 250, 250), 0, 1, 15}, {.pickable = false}}}, {}});
    const auto account = resources.snapshot();
    auto pressure = resources.tryReserve(ResourceKind::preparation,
        account.budget.temporaryBytes - account.temporaryBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Cannot deny temporary UI raster memory");
    snapshot(renderer, view);
    expect(renderer.unavailableUi().size() == 1 && renderer.unavailableUi().front() == id &&
           renderer.unavailableOverlays().empty() && renderer.pickOverlays({320, 200}).size() == 1,
           "UI admission failure leaked into map picking");
    pressure.reset();
    snapshot(renderer, view);
    expect(renderer.unavailableUi().empty() && renderer.visibilityReport().uiElements == 1,
           "UI did not recover when memory became available");
    renderer.applyOverlayBatch({{}, {id}});
    renderer.applyUiBatch({{}, {id}});
    expect(snapshot(renderer, view).rgba == baseline.rgba, "UI or map artwork survived removal");
}

void testReliefTiltContinuity(chart::Renderer& renderer) {
    const chart::Point viewport{width, height};
    const chart::Point probe{width * 0.5, height * 0.5};
    chart::Navigation navigation;
    navigation.restore({{0, 0}, 2, 0, 61}, viewport);
    const auto terrain = uniformHeightTile(0, chart::TerrainSurface::land);
    renderer.setTerrainTiles({terrain});
    snapshot(renderer, navigation.view());
    expect(renderer.presentedTerrainTile(terrain->id, terrain.get()), "The tilt fixture did not present terrain");
    const auto uploads = renderer.geometryActivity().reliefUploads;

    for (double tilt : {59.0, 60.0, 61.0, 59.0}) {
        navigation.orient(7, tilt - navigation.view().tilt, probe);
        snapshot(renderer, navigation.view());
        expect(renderer.presentedTerrainTile(terrain->id, terrain.get()), "A small tilt reversal dropped presented terrain");
        expect(renderer.geometryActivity().reliefUploads == uploads,
               "A small tilt reversal uploaded an unchanged height tile");
    }
    navigation.orient(0, -1, probe);
    snapshot(renderer, navigation.view());
    expect(!renderer.presentedTerrainTile(terrain->id, terrain.get()), "Relief stayed visible at the exit tilt");
    navigation.orient(0, 2, probe);
    snapshot(renderer, navigation.view());
    expect(!renderer.presentedTerrainTile(terrain->id, terrain.get()), "Relief reappeared before the entry tilt");
    renderer.setTerrainTiles({});
}

chart::Raster settledTerrain(chart::Renderer& renderer, chart::View view);

void testDepthAttachmentUnderGpuPressure(SDL_Window* window) {
    using namespace chart;
    constexpr std::size_t mib = 1024 * 1024;
    constexpr std::size_t gpuBudget = 32 * mib;
    auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = gpuBudget});
    const auto pressure = resources->tryReserve(ResourceKind::gpuOther, gpuBudget - 6 * mib);
    expect(pressure.has_value(), "Could not reserve GPU memory for the depth attachment test");
    Renderer renderer(window, {.samples = 4, .resources = resources});
    View view{{}, 100, 0, 65};
    view.relief.mode = ReliefPresentation::exploration;
    const auto root = uniformHeightTile(-600, TerrainSurface::water);
    renderer.setTerrainTiles({root});
    const auto image = settledTerrain(renderer, view);
    expect(!image.rgba.empty() && renderer.presentedTerrainTile(root->id, root.get()),
           "GPU pressure must reduce multisampling before removing the terrain depth attachment");
}

void testMultisamplingPreservesChartHeadroom(SDL_Window* window) {
    using namespace chart;
    constexpr std::size_t mib = 1024 * 1024;
    constexpr auto attachmentKind = static_cast<std::size_t>(ResourceKind::gpuOther);
    std::size_t multisampledBytes{};
    {
        const auto resources = std::make_shared<ResourceManager>();
        Renderer renderer(window, {.samples = 4, .resources = resources});
        expect(renderer.prepareDrawable(), "Could not prepare the multisample headroom fixture");
        multisampledBytes = resources->snapshot().bytes[attachmentKind];
    }
    auto official = testChart();
    official.tiles.resize(1);
    official.tiles.front().layer = ChartLayer::coverage;
    const auto root = uniformHeightTile(-600, TerrainSurface::water);
    View view{{}, 100, 0, 65};
    view.relief.mode = ReliefPresentation::nautical3d;
    const auto drawScene = [&](Renderer& renderer) {
        renderer.addChart(official);
        renderer.setActiveCharts(std::array<const Chart*, 1>{&official});
        renderer.setTerrainTiles({root});
        const auto image = settledTerrain(renderer, view);
        expect(pixel(image, width / 2, height / 2) == areaColor &&
                   renderer.visibilityReport().resourceLimitedTiles == 0 &&
                   renderer.presentedTerrainTile(root->id, root.get()),
               "Multisampling starved chart coverage or fallback terrain");
    };
    std::size_t singleSamplePeak{};
    {
        const auto resources = std::make_shared<ResourceManager>();
        Renderer renderer(window, {.samples = 1, .resources = resources});
        expect(renderer.prepareDrawable(), "Could not prepare the single-sample headroom fixture");
        if (multisampledBytes <= resources->snapshot().bytes[attachmentKind]) return;
        drawScene(renderer);
        singleSamplePeak = resources->snapshot().peakGpuBytes;
    }
    // The multisample attachments fit on their own and leave less than one
    // chart page. The same available memory fits the entire single-sample scene.
    const auto available = std::max(multisampledBytes + mib, singleSamplePeak + mib / 4);
    const auto budget = std::max(32 * mib, 2 * available);
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = budget});
    const auto pressure = resources->tryReserve(ResourceKind::gpuOther, budget - available);
    expect(pressure.has_value(), "Could not constrain the multisample headroom fixture");
    Renderer renderer(window, {.samples = 4, .resources = resources});
    drawScene(renderer);
}

void testTerrainReplacementAllocationFailure(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    constexpr View view{{}, 1, 0, 70};
    const auto original = uniformHeightTile(0, TerrainSurface::water);
    const auto replacement = uniformHeightTile(0, TerrainSurface::land);
    renderer.setTerrainTiles({original});
    const auto initial = snapshot(renderer, view);
    snapshot(renderer, view);
    expect(renderer.presentedTerrainTile(original->id, original.get()), "The fixture did not present the old terrain");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    const auto allocatorCalls = injectedAllocationCalls;

    renderer.setTerrainTiles({replacement});
    injectedAllocationResult = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    const auto rejected = snapshot(renderer, view);
    injectedAllocationResult = VK_SUCCESS;
    expect(injectedAllocationCalls > allocatorCalls && rejected.rgba == initial.rgba &&
               renderer.presentedTerrainTile(original->id, original.get()) &&
               renderer.visibilityReport().resourceLimitedRelief == 1 &&
               renderer.geometryActivity().reliefUploads == uploads,
           "A failed heightfield replacement must retain the original presented terrain");

    const auto recoveryStart = snapshot(renderer, view);
    expect(recoveryStart.rgba == initial.rgba && renderer.visibilityReport().terrainTransitionPending,
           "A successful retry must start from the retained surface");
    const auto recovered = settledTerrain(renderer, view);
    expect(recovered.rgba != initial.rgba && renderer.presentedTerrainTile(replacement->id, replacement.get()) &&
               renderer.visibilityReport().resourceLimitedRelief == 0 &&
               renderer.geometryActivity().reliefUploads == uploads + 1,
           "A successful retry must replace the retained heightfield with one upload");
}

void testTerrainRetryAfterChartRetirement(SDL_Window* window, bool keepCached) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>();
    Renderer renderer(window, {.samples = 1, .resources = resources});
    constexpr View view{{}, 1, 0, 70};
    constexpr auto geometry = static_cast<std::size_t>(ResourceKind::gpuGeometry);
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto idle = resources->snapshot().bytes[geometry];

    auto official = testChart();
    official.tiles.resize(1);
    official.tiles.front().vertices.resize(150'000);
    renderer.addChart(official);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&official});
    snapshot(renderer, view);
    const auto occupied = resources->snapshot();
    expect(occupied.bytes[geometry] > idle, "The fixture did not allocate an ENC geometry page");
    const auto pressure = resources->tryReserve(ResourceKind::gpuOther, occupied.budget.gpuBytes - occupied.gpuBytes,
                                                Priority::criticalOverlay);
    expect(pressure.has_value(), "The fixture did not exhaust GPU memory with the ENC page resident");

    const auto terrain = uniformHeightTile(0, TerrainSurface::land);
    {
        const HoldQueriedFences hold;
        if (keepCached) renderer.setActiveCharts({});
        else renderer.removeChart(official);
        renderer.setTerrainTiles({terrain});
        snapshot(renderer, view);
        expect(renderer.visibilityReport().resourceLimitedRelief == 1 &&
                   !renderer.presentedTerrainTile(terrain->id, terrain.get()) &&
                   !renderer.reliefUploadMayRetry(),
               "A retired ENC page must postpone terrain admission while its fence is pending");
    }
    expect(renderer.reliefUploadMayRetry(), "The completed ENC fence must wake the stationary terrain retry");
    snapshot(renderer, view);
    // An inactive page can still contain valid cached tiles. The first
    // retry reclaims that page and schedules the upload on the next frame.
    if (keepCached && renderer.reliefUploadMayRetry()) snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedRelief == 0 &&
               renderer.presentedTerrainTile(terrain->id, terrain.get()),
           "Released ENC geometry memory must admit stationary terrain");
    if (keepCached) renderer.removeChart(official);
}

void testChartAdmissionAfterTerrainRetirement(SDL_Window* window) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>();
    Renderer renderer(window, {.samples = 1, .resources = resources});
    View view{{}, 1, 0, 70};
    view.relief.mode = ReliefPresentation::nautical3d;
    constexpr auto geometry = static_cast<std::size_t>(ResourceKind::gpuGeometry);
    auto official = testChart();
    official.tiles.resize(1);
    official.tiles.front().layer = ChartLayer::coverage;
    official.tiles.front().vertices.resize(150'000);
    const std::array<const Chart*, 1> active{&official};

    renderer.addChart(official);
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto idleGeometry = resources->snapshot().bytes[geometry];
    std::size_t chartBytes{};
    // Warm staging buffers in both frame slots on discrete GPUs, retiring
    // the chart page before each subsequent admission.
    for (int i = 0; i < 2; ++i) {
        renderer.setActiveCharts(active);
        const auto image = snapshot(renderer, view);
        expect(pixel(image, width / 2, height / 2) == areaColor, "The fixture did not display ENC coverage");
        chartBytes = resources->snapshot().bytes[geometry] - idleGeometry;
        renderer.removeChart(official);
        snapshot(renderer, view);
        snapshot(renderer, view);
        renderer.addChart(official);
    }
    const auto idle = resources->snapshot();
    expect(chartBytes > 0 && idle.bytes[geometry] == idleGeometry,
           "The fixture did not isolate the ENC geometry allocation");

    const auto terrain = uniformHeightTile(0, TerrainSurface::land);
    renderer.setTerrainTiles({terrain});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
    const auto occupied = resources->snapshot();
    expect(renderer.presentedTerrainTile(terrain->id, terrain.get()) && occupied.bytes[geometry] > idleGeometry &&
           occupied.gpuBytes > idle.gpuBytes && occupied.gpuBytes < idle.gpuBytes + chartBytes,
           "The fixture did not present the terrain root and index buffer");
    auto pressure = resources->tryReserve(ResourceKind::gpuOther, idle.budget.gpuBytes - idle.gpuBytes - chartBytes,
                                          Priority::criticalOverlay);
    expect(pressure.has_value(), "The fixture could not limit GPU memory to the ENC page or terrain");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    renderer.setActiveCharts(active);
    {
        const HoldQueriedFences hold;
        snapshot(renderer, view);
        expect(renderer.visibilityReport().resourceLimitedTiles == 1 && renderer.chartGeometryUploadPending() &&
               !renderer.chartGeometryUploadMayRetry(), "The ENC retry must wait for the terrain fence");
    }
    expect(renderer.chartGeometryUploadMayRetry(), "The completed terrain fence must wake the stationary ENC retry");
    for (int i = 0; i < 3; ++i) {
        const auto image = snapshot(renderer, view);
        expect(pixel(image, width / 2, height / 2) == areaColor &&
               renderer.visibilityReport().resourceLimitedTiles == 0 &&
               resources->snapshot().bytes[geometry] == idleGeometry + chartBytes &&
               renderer.geometryActivity().reliefUploads == uploads,
               "The ENC must reclaim the terrain index buffer and retain its coverage without upload churn");
    }
    pressure.reset();
    expect(renderer.reliefUploadMayRetry(), "Restored GPU headroom did not wake the stationary terrain retry");
    const auto restored = snapshot(renderer, view);
    expect(pixel(restored, width / 2, height / 2) == areaColor &&
           renderer.presentedTerrainTile(terrain->id, terrain.get()) &&
           renderer.geometryActivity().reliefUploads == uploads + 1,
           "Restored terrain must keep the higher-priority ENC coverage visible");
}

void testChartAdmissionAfterSharedGpuRelease(SDL_Window* window) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = 64U << 20});
    Renderer renderer(window, {.samples = 1, .resources = resources});
    auto official = testChart();
    official.tiles.resize(1);
    official.tiles.front().layer = ChartLayer::coverage;
    official.tiles.front().vertices.resize(150'000);
    constexpr View view{{}, 1};
    renderer.addChart(official);
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto usage = resources->snapshot();
    expect(usage.budget.gpuBytes > usage.gpuBytes + 1024, "No free GPU memory for the shared reservation");
    auto other = resources->tryReserve(ResourceKind::gpuOther, usage.budget.gpuBytes - usage.gpuBytes - 1024,
                                      Priority::criticalOverlay);
    expect(other.has_value(), "The fixture could not hold the available shared GPU memory");
    const std::array<const Chart*, 1> active{&official};
    renderer.setActiveCharts(active);
    const auto limited = snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedTiles == 1 && renderer.chartGeometryUploadPending() &&
           !renderer.chartGeometryUploadMayRetry() && pixel(limited, width / 2, height / 2) != areaColor,
           "The stationary ENC must wait for shared memory without repeatedly attempting admission");

    other.reset();
    expect(renderer.chartGeometryUploadMayRetry(),
           "Shared GPU memory released on another canvas did not wake the stationary ENC retry");
    const auto recovered = snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedTiles == 0 && !renderer.chartGeometryUploadPending() &&
           pixel(recovered, width / 2, height / 2) == areaColor,
           "Released shared GPU memory must admit the ENC at the unchanged camera");
}

// The coordinate grid is optional, so its memory must never cost chart coverage.
void testGpuMemoryReuse(SDL_Window* window) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = 64U << 20});
    const auto others = driverMemory;
    const auto held = [&] {
        std::size_t bytes{};
        for (const auto& [memory, size] : driverMemory) {
            if (!others.contains(memory)) bytes += size;
        }
        return bytes;
    };
    {
        Renderer renderer(window, {.samples = 1, .resources = resources});
        constexpr int frames = 24;
        constexpr OverlayId firstText = 9000, texts = 4;
        // The status bar draws its position again with every step.
        const auto pan = [&] {
            const auto before = driverAllocations;
            for (int i = 0; i < frames; ++i) {
                OverlayBatch batch;
                for (OverlayId id = 0; id < texts; ++id) {
                    batch.upsert.push_back({firstText + id,
                        OverlayAnnotation{{20, 30. + 24 * id}, std::to_string(40.1 + 0.01 * i + id), true, 200},
                        {labelColor, 0, 1, 14}, {.pickable = false}});
                }
                expect(renderer.applyUiBatch(std::move(batch)).rejected.empty(), "The fixture text was rejected");
                snapshot(renderer, {{i * 9.0, i * 4.0}, 1});
            }
            return driverAllocations - before;
        };
        pan();
        if (const auto repeated = pan(); repeated >= frames / 2) {
            throw std::runtime_error("Panning allocated GPU memory " + std::to_string(repeated) + " times");
        }

        // The memory of the texts stays for the next textures, within its limit.
        renderer.applyUiBatch({{}, {firstText, firstText + 1, firstText + 2, firstText + 3}});
        for (int i = 0; i < 3; ++i) snapshot(renderer, {{}, 1});
        const auto usage = resources->snapshot();
        expect(held() > usage.gpuBytes && held() <= usage.gpuBytes + (16U << 20), "Unexpected idle GPU memory");

        // A chart that needs the rest of the budget gets it from the idle memory.
        auto official = testChart();
        official.tiles.resize(1);
        official.tiles.front().vertices.resize(150'000);
        constexpr std::size_t room = 24U << 20;
        const auto pressure = resources->tryReserve(ResourceKind::gpuOther, usage.budget.gpuBytes - usage.gpuBytes - room,
                                                    Priority::criticalOverlay);
        expect(pressure.has_value(), "The fixture could not limit GPU memory");
        renderer.addChart(official);
        renderer.setActiveCharts(std::array<const Chart*, 1>{&official});
        for (int i = 0; i < 3; ++i) snapshot(renderer, {{}, 1});
        const auto full = resources->snapshot();
        expect(renderer.visibilityReport().resourceLimitedTiles == 0, "Idle GPU memory kept a chart out");
        expect(held() <= full.budget.gpuBytes - (usage.budget.gpuBytes - usage.gpuBytes - room),
               "Idle GPU memory exceeded the budget");
        renderer.removeChart(official);
    }
    expect(held() == 0, "The renderer leaked GPU memory");
}

void testChartAdmissionOverGraticule(SDL_Window* window, bool raster) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = 64U << 20});
    Renderer renderer(window, {.samples = 1, .resources = resources});
    constexpr View view{{}, 1};
    constexpr auto rasterColor = color(232, 76, 40);
    const auto official = std::make_shared<Chart>(testChart());
    if (raster) {
        auto page = std::make_shared<ChartRasterPage>();
        page->raster = {official->bounds, 256, 256, {}};
        for (int i = 0; i < 256 * 256; ++i) page->raster.rgba.insert(page->raster.rgba.end(), {232, 76, 40, 255});
        page->metresPerPixel = 1;
        official->tiles.clear();
        official->rasterPage = std::move(page);
    } else {
        official->tiles.resize(1);
        official->tiles.front().layer = ChartLayer::coverage;
        official->tiles.front().vertices.resize(150'000);
    }
    const auto ink = raster ? rasterColor : areaColor;
    const auto shown = [&](const Raster& image) { return pixel(image, width / 2 + 7, height / 2 + 7) == ink; };
    const auto limited = [&] {
        const auto report = renderer.visibilityReport();
        return report.resourceLimitedTiles + report.resourceLimitedRasterPages;
    };
    const std::array<const Chart*, 1> active{official.get()};
    // Warm the staging buffers of both frames before measuring the chart.
    std::size_t chartPeak{};
    for (int i = 0; i < 2; ++i) {
        renderer.addChart(official);
        renderer.setActiveCharts(active);
        const auto before = resources->snapshot().gpuBytes;
        const auto image = snapshot(renderer, view);
        chartPeak = resources->snapshot().gpuBytes - before;
        expect(shown(image), "The fixture did not display its chart");
        renderer.removeChart(*official);
        for (int frame = 0; frame < 3; ++frame) snapshot(renderer, view);
    }
    const auto plain = snapshot(renderer, view);
    const auto idle = resources->snapshot();
    const auto framed = [&](const Raster& image) { return pixel(image, 7, height / 2) != pixel(plain, 7, height / 2); };

    renderer.setGraticule(GraticuleStyle{});
    for (int i = 0; i < 3; ++i) expect(framed(snapshot(renderer, view)), "The coordinate grid did not appear");
    const auto occupied = resources->snapshot();
    expect(occupied.gpuBytes > idle.gpuBytes && occupied.gpuBytes < idle.gpuBytes + chartPeak,
           "The fixture did not isolate the memory of the grid");
    auto pressure = resources->tryReserve(ResourceKind::gpuOther, idle.budget.gpuBytes - idle.gpuBytes - chartPeak,
                                          Priority::criticalOverlay);
    expect(pressure.has_value(), "The fixture could not limit GPU memory to the chart");
    renderer.addChart(official);
    renderer.setActiveCharts(active);
    expect(shown(snapshot(renderer, view)) && !limited(), "A resident grid must give its memory to the chart");
    for (int i = 0; i < 3; ++i) {
        expect(shown(snapshot(renderer, view)) && !limited(), "The grid took memory back from the chart");
    }

    // The same choice in a single frame, with neither resident.
    renderer.removeChart(*official);
    renderer.setGraticule({});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
    renderer.setGraticule(GraticuleStyle{});
    renderer.addChart(official);
    renderer.setActiveCharts(active);
    expect(shown(snapshot(renderer, view)) && !limited(), "The grid was admitted before the chart");

    pressure.reset();
    const auto restored = snapshot(renderer, view);
    expect(shown(restored) && framed(restored), "The grid did not return with the memory");
    renderer.removeChart(*official);
}

void testNightShadow(chart::Renderer& renderer) {
    using namespace chart;
    const auto light = [](const Raster& image, View view, GeoPoint position) {
        const auto at = ChartCoordinates(view, {width, height}, {width, height}).screenAtGeo(position);
        const auto rgba = pixel(image, static_cast<int>(at.x), static_cast<int>(at.y));
        return static_cast<int>((rgba & 0xffU) + (rgba >> 8 & 0xffU) + (rgba >> 16 & 0xffU));
    };
    // The June sun stands over 60 degrees east, so midnight is at 120 degrees west.
    constexpr GeoPoint sun{60, 23.4};
    constexpr GeoPoint noon{60, 10}, midnight{-120, 10}, dusk{160, 0}, midnightSun{-120, 75}, polarNight{60, -75};
    for (const auto& [rotation, tilt] : {std::pair{0.0, 0.0}, {90.0, 0.0}, {-20.0, 30.0}}) {
        Navigation navigation;
        navigation.setReliefEnabled(false);
        navigation.restore({toProjected({150, 0}), 1e9, rotation, tilt}, {width, height});
        const auto view = navigation.view();
        renderer.setNightShadow({});
        const auto plain = snapshot(renderer, view);
        renderer.setNightShadow(sun);
        const auto shaded = snapshot(renderer, view);
        const auto change = [&](GeoPoint position) { return light(plain, view, position) - light(shaded, view, position); };
        expect(change(noon) == 0, "The shadow covered the day side");
        expect(change(midnight) > 0, "The night side has no shadow");
        expect(change(dusk) > 0 && change(dusk) < change(midnight), "Twilight should be lighter than the night");
        if (rotation == 0) {
            // These latitudes only fit in a view that shows the whole height of the world.
            auto north = view, south = view;
            north.center.y = toProjected(midnightSun).y;
            south.center.y = toProjected(polarNight).y;
            const auto compare = [&](View other, GeoPoint position) {
                renderer.setNightShadow({});
                const auto before = light(snapshot(renderer, other), other, position);
                renderer.setNightShadow(sun);
                return before - light(snapshot(renderer, other), other, position);
            };
            expect(compare(north, midnightSun) == 0, "The midnight sun set");
            expect(compare(south, polarNight) > 0, "The sun rose in the polar night");
        }
    }
    const View region{toProjected(midnight), 1'000};
    const auto shaded = snapshot(renderer, region);
    renderer.setNightShadow({});
    expect(shaded.rgba == snapshot(renderer, region).rgba, "The shadow must not cover a regional chart");
}

void testDecluttering(chart::Renderer& renderer, const chart::Chart& chart) {
    renderer.addChart(chart);
    const std::array active{&chart};
    renderer.setActiveCharts(active);
    const auto terrain = uniformHeightTile(10, chart::TerrainSurface::land);
    renderer.setTerrainTiles({terrain});
    const auto flat = snapshot(renderer, {{0, 0}, 1, 0, 60});
    for (const auto color : {labelColor, soundingColor, otherSymbolColor, firstBuoyColor, secondBuoyColor,
                             separateBuoyColor}) {
        expect(hasColor(flat, color), "The normal chart should render all fixture symbols at 60 degrees");
    }

    const auto far = snapshot(renderer, {{0, 0}, 10, 0, 80});
    expect(hasColor(far, labelColor), "A geographical label should remain visible in the relief overview");
    for (const auto color : {soundingColor, otherSymbolColor, firstBuoyColor, secondBuoyColor, separateBuoyColor}) {
        expect(!hasColor(far, color), "The relief overview should hide soundings and other symbols including buoys");
    }

    for (const double rotation : {0.0, 90.0}) {
        const auto close = snapshot(renderer, {{0, 0}, 2, rotation, 80});
        expect(renderer.presentedTerrainTile(terrain->id, terrain.get()),
               "The close chart symbols must be shown with resident terrain");
        expect(hasColor(close, labelColor), "A geographical label should remain visible at close range");
        expect(!hasColor(close, soundingColor) && !hasColor(close, otherSymbolColor),
               "Soundings and unselected symbols should stay hidden at close range");
        expect(hasColor(close, separateBuoyColor), "A nonoverlapping buoy should be visible at close range");
        expect(hasColor(close, firstBuoyColor) != hasColor(close, secondBuoyColor),
               "Overlapping buoy footprints should produce exactly one marker at close range");
    }

    const chart::View closeView{{0, 0}, 2, 0, 80};
    chart::ChartDisplay display;
    display.layers &= ~chart::layerBit(chart::ChartLayer::contours);
    renderer.setChartDisplay(display);
    const auto filtered = snapshot(renderer, closeView);
    expect(hasColor(filtered, labelColor) && renderer.presentedTerrainTile(terrain->id, terrain.get()),
           "Filtering an individual chart layer disabled relief");
    display.nautical = false;
    renderer.setChartDisplay(display);
    const auto onlyTerrain = snapshot(renderer, closeView);
    expect(!hasColor(onlyTerrain, labelColor) && !hasColor(onlyTerrain, separateBuoyColor) &&
               renderer.presentedTerrainTile(terrain->id, terrain.get()),
           "Disabling the chart must hide all its annotations and retain terrain");
    display.nautical = true;
    renderer.setChartDisplay(display);
    expect(snapshot(renderer, closeView).rgba == filtered.rgba,
           "Restoring the chart must preserve the filtered portrayal and camera");
    renderer.setChartDisplay({.layers = chart::nauticalChartLayers});
    const auto chartOnly = snapshot(renderer, closeView);
    expect(!renderer.presentedTerrainTile(terrain->id, terrain.get()) && hasColor(chartOnly, areaColor) &&
               hasColor(chartOnly, labelColor), "Isolated nautical charts still used the terrain surface");
    renderer.setChartDisplay({});
    renderer.setTerrainTiles({});
    const auto noDem = snapshot(renderer, {{0, 0}, 2, 0, 80});
    expect(hasColor(noDem, areaColor), "Nautical fills must retain their chart colors while terrain is unavailable");
    expect(hasColor(noDem, labelColor) && !hasColor(noDem, soundingColor) && !hasColor(noDem, otherSymbolColor),
           "Steep relief decluttering should also apply while the DEM is unavailable");
    renderer.removeChart(chart);
}

chart::SymbolAtlas paletteAtlas(std::uint32_t token, std::uint32_t tokenColor, std::uint32_t background) {
    chart::SymbolAtlas atlas;
    atlas.rgba = {255, 255, 255, 255};
    atlas.width = atlas.height = 1;
    atlas.background = background;
    atlas.palette.assign(chart::paletteTokenCount, chart::color(0, 0, 0));
    atlas.palette[token] = tokenColor;
    return atlas;
}

void testPaletteSwitch(chart::Renderer& renderer) {
    // The western square has a palette token and the eastern square a plain color.
    constexpr std::uint32_t token = 37;
    constexpr auto plainColor = chart::color(230, 180, 20);
    chart::Chart fixture;
    fixture.bounds = {-200, -150, 200, 150};
    chart::Tile tile;
    tile.bounds = fixture.bounds;
    for (const auto& [square, color] : {std::pair{chart::Bounds{-200, -150, 0, 150}, chart::paletteToken(token)},
                                        std::pair{chart::Bounds{0, -150, 200, 150}, plainColor}}) {
        for (const auto point : triangles(square)) {
            tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, color});
        }
    }
    fixture.tiles.push_back(std::move(tile));
    renderer.addChart(fixture);
    const std::array<const chart::Chart*, 1> active{&fixture};
    renderer.setActiveCharts(active);

    const chart::View view{{0, 0}, 1, 0, 0};
    for (const auto& [tokenColor, background] : {std::pair{chart::color(20, 140, 60), chart::color(200, 210, 220)},
                                                 std::pair{chart::color(90, 10, 10), chart::color(5, 5, 20)}}) {
        renderer.setAtlas(paletteAtlas(token, tokenColor, background));
        const auto image = snapshot(renderer, view);
        expect(pixel(image, width / 2 - 100, height / 2) == tokenColor,
               "A palette token should be drawn in the color of the current palette");
        expect(pixel(image, width / 2 + 100, height / 2) == plainColor,
               "A plain color should not change with the palette");
        expect(pixel(image, 5, 5) == background, "The background should follow the palette");
    }
    renderer.removeChart(fixture);
}

void testCommunityWaterPattern(chart::Renderer& renderer) {
    using namespace chart;
    constexpr auto water = color(189, 223, 242);
    constexpr auto ink = color(108, 163, 197);
    auto atlas = paletteAtlas(communityWaterPaletteIndex, water, color(100, 100, 100));
    atlas.waterPattern = {{0, 0, 1, 1}, {8, 3}, {49, 42}, -11, ink};
    atlas.palette[37] = water;
    atlas.palette[communityWaterPaletteIndex - 1] = water;
    renderer.setAtlas(atlas);

    // Adjacent OSEA base and depth fills have independent origins. The third panel
    // uses an ordinary token with the same display colour as the water.
    Chart chart;
    chart.bounds = {-300, -180, 300, 180};
    for (int i = 0; i < 3; ++i) {
        auto& tile = chart.tiles.emplace_back();
        const double west = -300 + i * 200;
        tile.bounds = {west, -180, west + 200, 180};
        tile.origin = tile.bounds.center();
        for (auto point : triangles({-100, -180, 100, 180})) {
            tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0,
                                     paletteToken(i == 2 ? 37 : communityWaterPaletteIndex - i)});
        }
    }
    renderer.addChart(chart);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&chart});
    const auto before = snapshot(renderer, {{0, 0}, 1, 0, 0});
    const auto after = snapshot(renderer, {{7, 5}, 1, 0, 0});
    int marks = 0;
    for (int y = 40; y < 350; ++y) {
        for (int x = 40; x < 410; ++x) {
            const auto sample = pixel(before, x, y);
            marks += sample == ink;
            expect(sample == pixel(after, x - 7, y + 5), "Water lattice slipped during pan");
            if (x + 49 < 410) {
                expect(sample == pixel(before, x + 49, y), "Pattern phase changed across tiles");
            }
        }
        for (int x = 430; x < 600; ++x) {
            expect(pixel(before, x, y) == water, "Community stipple leaked into an ordinary chart fill");
        }
    }
    expect(marks > 900 && marks < 1700, "Missing or excessive survey pattern ink");
    renderer.removeChart(chart);
}

void testWorldOverview(chart::Renderer& renderer) {
    constexpr auto background = chart::color(148, 174, 188);
    constexpr auto coverage = chart::color(65, 165, 210);
    constexpr std::array<std::uint8_t, 4> rasterPixel{220, 85, 105, 255};
    constexpr auto rasterInk = chart::color(rasterPixel[0], rasterPixel[1], rasterPixel[2]);
    renderer.setTerrainTiles({});
    renderer.setAtlas(paletteAtlas(0, background, background));

    // An offshore NOAA overview cell, approximately the width of a region.
    const auto center = chart::mercator(-142, 25);
    chart::Chart cell;
    cell.name = "US1OVR";
    cell.compilationScale = 3'500'000;
    cell.usageBand = 1;
    cell.bounds = {center.x - 800'000, center.y - 500'000, center.x + 800'000, center.y + 500'000};
    chart::Tile tile;
    tile.origin = center;
    tile.bounds = cell.bounds;
    tile.layer = chart::ChartLayer::coverage;
    for (const auto point : triangles({-800'000, -500'000, 800'000, 500'000})) {
        tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, coverage});
    }
    cell.tiles.push_back(std::move(tile));
    const std::array<const chart::Chart*, 1> active{&cell};

    constexpr unsigned rasterSize = 4;
    chart::Raster raster{cell.bounds, rasterSize, rasterSize, {}};
    for (unsigned pixel = 0; pixel < rasterSize * rasterSize; ++pixel) {
        raster.rgba.insert(raster.rgba.end(), rasterPixel.begin(), rasterPixel.end());
    }
    renderer.addChart(cell);
    for (const auto rotation : {0.0, 25.0}) {
        const chart::View overview{{0, 0}, chart::worldWidth / width, rotation, 0};
        renderer.setActiveCharts({});
        const auto coastline = snapshot(renderer, overview);
        expect(hasColor(coastline, chart::worldCoastlineColor(background)),
               "The world overview must show the coastline");
        renderer.setActiveCharts(active);
        expect(snapshot(renderer, overview).rgba == coastline.rgba,
               "The active offshore ENC must stay out of the world overview when rotated");
        renderer.setRaster(raster);
        expect(snapshot(renderer, overview).rgba == coastline.rgba,
               "A resident NOAA raster must stay out of the world overview when rotated");
        renderer.clearRaster();
    }

    const chart::View regional{center, 1'000, 25, 0};
    expect(hasColor(snapshot(renderer, regional), coverage),
           "The same ENC coverage must appear in the rotated regional view");
    renderer.setRaster(raster);
    expect(hasColor(snapshot(renderer, regional), rasterInk),
           "The NOAA raster must appear in the rotated regional view");
    renderer.clearRaster();

    renderer.setChartDisplay({.layers = chart::layerBit(chart::ChartLayer::coverage)});
    expect(hasColor(snapshot(renderer, {{0, 0}, chart::worldWidth / width, 25, 0}), coverage),
           "Explicit coverage layer inspection must be available at world scale");
    renderer.setChartDisplay({});
    renderer.removeChart(cell);
}

void testBostonMetadata(const std::filesystem::path& cache) {
    chart::ChartSources sources;
    sources.cacheDirectory = cache;
    sources.noaaCells = {"US5BOSCD"};
    sources.offline = true;
    sources.allowBasicPortrayal = false;
    std::array<std::size_t, 4> tagged{};
    std::size_t vertices = 0;
    chart::streamCharts(sources, [&](chart::Chart cell) {
        for (const auto& tile : cell.tiles) {
            vertices += tile.vertices.size();
            for (const auto& range : tile.reliefRanges) {
                switch (range.kind) {
                case chart::ReliefKind::area: tagged[0] += range.vertexCount; break;
                case chart::ReliefKind::geographicLabel: tagged[1] += range.vertexCount; break;
                case chart::ReliefKind::buoy: tagged[2] += range.vertexCount; break;
                case chart::ReliefKind::lighthouse: tagged[3] += range.vertexCount; break;
                }
            }
        }
    });
    expect(tagged[0] > 0 && tagged[1] > 0 && tagged[2] > 0 && tagged[3] > 0,
           "The Boston ENC should provide relief areas, geographical labels, buoys and lighthouses");
    expect(tagged[0] + tagged[1] + tagged[2] + tagged[3] < vertices,
           "The Boston ENC should omit soundings and other chart content from its relief metadata");
}

void testDynamicOverlays(chart::Renderer& renderer, const chart::Chart& fixture,
                         const chart::ResourceManager& resources) {
    using namespace chart;
    const std::array<const Chart*, 1> active{&fixture};
    renderer.addChart(fixture);
    renderer.setActiveCharts(active);
    const auto terrain = uniformHeightTile(18, TerrainSurface::land);
    renderer.setTerrainTiles({terrain});
    const View view{{0, 0}, 2, 37, 72};
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    // Complete both frame slots so the terrain upload cannot free staging
    // memory during the overlay pressure check.
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto before = snapshot(renderer, view);
    expect(renderer.presentedTerrainTile(terrain->id, terrain.get()), "The overlay fixture did not present terrain");
    const auto baseline = renderer.geometryActivity();
    constexpr auto cyan = color(9, 233, 215);
    constexpr auto purple = color(179, 34, 120);
    const OverlayPolicy critical{.priority = 100, .safetyCritical = true};
    const auto position = toGeographic({-120, 45});
    const OverlayStyle style{cyan, cyan, 2, 20};
    renderer.applyOverlayBatch({{
        {501, OverlaySymbol{position, 20}, style, critical},
        {502, OverlayPoint{position}, {purple, purple, 2, 28}, {.zOrder = 800}},
        {503, OverlayCircle{position, 52}, {color(30, 85, 194)}, {.pickable = false}}
    }, {}});
    const auto account = resources.snapshot();
    auto pressure = resources.tryReserve(ResourceKind::gpuOther, account.budget.gpuBytes - account.gpuBytes);
    expect(pressure.has_value(), "The fixture must be able to occupy all available GPU budget");
    expect(snapshot(renderer, view).rgba == before.rgba && renderer.visibilityReport().resourceLimitedOverlays == 3,
           "Budget-rejected overlay buffers should leave the chart visible and report the degradation");
    expect(renderer.pickOverlays(coordinates.screenAtGeo(position)).empty(),
           "A budget-rejected overlay must not register a hit");
    expect(renderer.geometryActivity().overlayUploads == baseline.overlayUploads,
           "No overlay geometry should be uploaded when its buffer cannot be reserved");
    pressure.reset();

    const auto first = snapshot(renderer, view);
    expect(first.rgba != before.rgba && hasColor(first, cyan),
           "Safety-critical overlays must paint over regular overlays and steep terrain");
    auto hits = renderer.pickOverlays(coordinates.screenAtGeo(position));
    expect(!hits.empty() && hits.front().id == 501, "A safety-critical overlay must be the first hit");

    const auto moved = toGeographic({140, -60});
    renderer.applyOverlayBatch({{{501, OverlaySymbol{moved, 75}, style, critical}}, {502, 503}});
    const auto second = snapshot(renderer, view);
    expect(second.rgba != first.rgba && renderer.pickOverlays(coordinates.screenAtGeo(position)).empty(),
           "An incremental move and removal must update the visible and pickable geometry");
    hits = renderer.pickOverlays(coordinates.screenAtGeo(moved));
    expect(hits.size() == 1 && hits.front().id == 501, "The moved symbol must match its logical coordinates");
    const auto end = renderer.geometryActivity();
    expect(end.chartUploads == baseline.chartUploads && end.reliefUploads == baseline.reliefUploads &&
               end.overlayUploads == baseline.overlayUploads + 2,
           "Dynamic updates must upload only the overlay buffer");
    expect(resources.snapshot().gpuBytes > account.gpuBytes && renderer.visibilityReport().resourceLimitedOverlays == 0,
           "Overlay buffers should be charged to the managed GPU budget after pressure is released");

    const auto resident = resources.snapshot();
    auto cpuPressure = resources.tryReserve(ResourceKind::overlayGeometry,
        resident.budget.cpuBytes - resident.budget.temporaryBytes - (resident.cpuBytes - resident.temporaryBytes),
        Priority::criticalOverlay);
    expect(cpuPressure.has_value(), "Fixture must be able to exhaust the CPU overlay budget");
    const auto rejected = renderer.applyOverlayBatch({{{501, OverlaySymbol{position, 20}, style, critical}}, {}});
    expect(rejected.rejected == std::vector<OverlayId>{501}, "Rejected overlay replacement must be reported");
    snapshot(renderer, view);
    hits = renderer.pickOverlays(coordinates.screenAtGeo(moved));
    expect(!hits.empty() && hits.front().id == 501 && renderer.visibilityReport().rejectedOverlayUpdates == 1,
           "The still-visible overlay must remain pickable after rejection");
    cpuPressure.reset();

    snapshot(renderer, view);
    const auto rasterBytes = resources.snapshot();
    auto image = std::make_shared<OverlayImage>(OverlayImage{4, 4, std::vector<std::uint8_t>(64, 255)});
    const OverlayRaster raster{image, {toGeographic({-360, 230}), toGeographic({-230, 230}),
                                      toGeographic({-360, 100}), toGeographic({-230, 100})}};
    const auto rasterCenter = coordinates.screenAtGeo(toGeographic({-295, 165}));
    renderer.applyOverlayBatch({{{504, raster, {}, {}}}, {}});
    pressure = resources.tryReserve(ResourceKind::gpuOther, rasterBytes.budget.gpuBytes - rasterBytes.gpuBytes);
    expect(pressure.has_value(), "The fixture must be able to exhaust the budget before the texture upload");
    expect(snapshot(renderer, view).rgba == second.rgba && renderer.visibilityReport().resourceLimitedOverlays == 1,
           "Budget-rejected raster textures should leave other overlays visible");
    expect(renderer.pickOverlays(rasterCenter).empty(), "A budget-rejected raster must not receive a hit");
    pressure.reset();
    expect(snapshot(renderer, view).rgba != second.rgba && renderer.visibilityReport().resourceLimitedOverlays == 0,
           "Raster textures should upload after releasing GPU budget");
    hits = renderer.pickOverlays(rasterCenter);
    expect(hits.size() == 1 && hits.front().id == 504, "A recovered raster must be pickable");

    OverlayPolyline track;
    for (int i = 0; i < 2000; ++i) track.points.push_back(toGeographic({-300 + i * 0.3, -150.}));
    renderer.applyOverlayBatch({{
        {505, std::move(track), {purple}, {.pickable = false}},
        {506, OverlaySymbol{toGeographic({150, 160}), 35}, style, {}}
    }, {}});
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto warm = renderer.geometryActivity();
    const auto relocated = toGeographic({180, -65});
    renderer.applyOverlayBatch({{{501, OverlaySymbol{relocated, 90}, style, critical}}, {}});
    snapshot(renderer, view);
    const auto single = renderer.geometryActivity();
    expect(single.overlayRebuiltMeshes == warm.overlayRebuiltMeshes + 1 && single.overlayRebuiltVertices > warm.overlayRebuiltVertices &&
               single.overlayVertexUploadBytes - warm.overlayVertexUploadBytes ==
                   (single.overlayRebuiltVertices - warm.overlayRebuiltVertices) * sizeof(Vertex),
           "Moving one symbol should rebuild and upload just that object's vertices");
    expect(single.chartUploads == warm.chartUploads && single.reliefUploads == warm.reliefUploads,
           "A standalone overlay move must leave chart and relief uploads unchanged");
    snapshot(renderer, view);

    auto changedRaster = raster;
    changedRaster.image = std::make_shared<OverlayImage>(OverlayImage{4, 4, std::vector<std::uint8_t>(64, 144)});
    renderer.applyOverlayBatch({{{504, std::move(changedRaster), {}, {}}}, {}});
    const auto beforeRasterUpdates = renderer.geometryActivity();
    snapshot(renderer, view);
    const auto rasterOnly = renderer.geometryActivity();
    expect(rasterOnly.overlayRebuiltMeshes == beforeRasterUpdates.overlayRebuiltMeshes &&
               rasterOnly.overlayVertexUploadBytes == beforeRasterUpdates.overlayVertexUploadBytes &&
               rasterOnly.overlayImageUploadBytes == beforeRasterUpdates.overlayImageUploadBytes + 64,
           "Replacing raster pixels should upload only the image");

    auto panned = view;
    panned.center = {45, -24};
    snapshot(renderer, panned);
    const ChartCoordinates afterPan(panned, size, size);
    hits = renderer.pickOverlays(afterPan.screenAtGeo(relocated));
    const auto pan = renderer.geometryActivity();
    expect(pan.overlayRebuiltMeshes == rasterOnly.overlayRebuiltMeshes &&
               pan.overlayVertexUploadBytes == rasterOnly.overlayVertexUploadBytes &&
               !hits.empty() && hits.front().id == 501,
           "A planar pan should translate cached vertices and preserve picking in a rotated, tilted view");

    renderer.applyOverlayBatch({{}, {501, 504, 505, 506}});
    expect(snapshot(renderer, view).rgba == before.rgba, "Removing overlays must restore the original frame");
    renderer.setActiveCharts({});
    renderer.removeChart(fixture);
    renderer.setTerrainTiles({});
}

void testMultipartHighlightAtDateline(chart::Renderer& renderer) {
    using namespace chart;
    std::vector<std::uint8_t> wkb{1, 4, 0, 0, 0, 2, 0, 0, 0}; // MultiPoint, two members.
    const auto appendCoordinate = [&](double value) {
        const auto bits = std::bit_cast<std::uint64_t>(value);
        for (unsigned shift = 0; shift < 64; shift += 8) wkb.push_back(static_cast<std::uint8_t>(bits >> shift));
    };
    for (const auto longitude : {179.995, -179.995}) {
        wkb.insert(wkb.end(), {1, 1, 0, 0, 0}); // Point.
        appendCoordinate(longitude);
        appendCoordinate(0.0);
    }
    renderer.applyOverlayBatch({{{510, OverlayHighlight{std::move(wkb)}, {}, {}}}, {}});
    const Point size{width, height};
    for (const auto longitude : {179.999, -179.999}) {
        const View view{mercator(longitude, 0), 4, 25, 65};
        snapshot(renderer, view);
        const ChartCoordinates coordinates(view, size, size);
        for (const auto member : {179.995, -179.995}) {
            const auto hits = renderer.pickOverlays(coordinates.screenAtGeo({member, 0}));
            expect(!hits.empty() && hits.front().id == 510, "Both dateline highlight members must remain visible and pickable");
        }
    }
    renderer.applyOverlayBatch({{}, {510}});
}

void testScaleDependentPortrayal(chart::Renderer& renderer,
                                 const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto channel = color(211, 46, 35);
    constexpr auto local = color(63, 179, 19);
    constexpr auto flare = color(247, 112, 26);
    constexpr auto sector = color(136, 57, 222);
    constexpr auto caption = color(192, 116, 235);
    constexpr auto activeSector = color(230, 22, 148);
    constexpr auto activeCaption = color(251, 165, 218);
    constexpr auto firstSafety = color(23, 41, 199);
    constexpr auto secondSafety = color(60, 147, 189);
    constexpr auto scamin = color(125, 101, 22);
    constexpr auto scaleMinimum = color(27, 92, 196);
    constexpr auto optional = color(233, 193, 46);
    constexpr auto shoal = color(11, 224, 189);
    constexpr auto deep = color(14, 163, 241);
    constexpr Point channelAnchor{-710, 0};
    constexpr Point localAnchor{-660, 0};
    constexpr Point captionAnchor{-560, 180};
    constexpr Point activeCaptionAnchor{-1050, 200};
    constexpr Point sourceAnchor{400, 210};
    constexpr Point minimumAnchor{750, 410};
    constexpr Point optionalAnchor{760, 90};
    constexpr Point shoalAnchor{450, -200};
    constexpr Point deepAnchor{450, -290};
    constexpr View close{{}, 4};
    constexpr View wide{{}, 8};
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "SCALE-FIXTURE";
    fixture->bounds = {-1250, -720, 1250, 720};
    fixture->generation = generation;
    Tile symbols;
    symbols.order = 12;
    symbols.layer = ChartLayer::symbols;
    Tile attachments;
    attachments.order = 13;
    attachments.layer = ChartLayer::symbols;
    Tile soundings;
    soundings.order = 18;
    soundings.layer = ChartLayer::soundings;
    const auto add = [](Tile& tile, Point anchor, std::uint32_t ink, std::uint32_t record, LayoutKind kind,
                        VisibilityMetadata visibility, std::optional<ReliefKind> relief = {}, float depth = 0,
                        const VisibilityController* controller = nullptr) {
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        addMarker(tile, anchor, ink, relief);
        tile.markFeature(record, first, depth);
        const auto group = kind == LayoutKind::sounding ? static_cast<std::uint32_t>(visibility.feature) : record;
        tile.markLayout({group, first, 6, depth, kind, false, visibility}, controller);
    };
    const VisibilityController channelController{channelAnchor,
        {.feature = 11, .fallbackMpp = 40, .category = VisibilityClass::channelAid}};
    const VisibilityController localController{localAnchor,
        {.feature = 12, .fallbackMpp = 20, .category = VisibilityClass::localMark}};
    add(symbols, channelAnchor, channel, 11, LayoutKind::aid,
        channelController.visibility, ReliefKind::buoy);
    add(symbols, localAnchor, local, 12, LayoutKind::aid,
        localController.visibility, ReliefKind::buoy);
    add(attachments, {-660, 92}, flare, 13, LayoutKind::symbol,
        {.feature = 13, .parent = 12, .fallbackMpp = 20, .category = VisibilityClass::localMark});
    add(attachments, {-550, -280}, sector, 14, LayoutKind::geometry,
        {.feature = 12, .parent = 12, .category = VisibilityClass::localMark, .dependentGeometry = true},
        {}, 0, &localController);
    add(attachments, captionAnchor, caption, 15, LayoutKind::navigationText,
        {.feature = 12, .parent = 12, .fallbackMpp = 10, .category = VisibilityClass::lightText});
    add(attachments, {-980, -200}, activeSector, 16, LayoutKind::geometry,
        {.feature = 11, .parent = 11, .category = VisibilityClass::channelAid, .dependentGeometry = true},
        {}, 0, &channelController);
    add(attachments, activeCaptionAnchor, activeCaption, 24, LayoutKind::navigationText,
        {.feature = 11, .parent = 11, .fallbackMpp = 10, .category = VisibilityClass::lightText});
    add(symbols, {0, 420}, firstSafety, 17, LayoutKind::symbol,
        {.feature = 17, .category = VisibilityClass::hazard, .mandatory = true});
    add(symbols, {50, 420}, secondSafety, 18, LayoutKind::symbol,
        {.feature = 18, .category = VisibilityClass::hazard, .mandatory = true});
    add(symbols, sourceAnchor, scamin, 19, LayoutKind::aid,
        {.feature = 19, .sourceScale = 20'000, .category = VisibilityClass::offshoreAid, .source = ScaleSource::s57},
        ReliefKind::buoy);
    add(symbols, minimumAnchor, scaleMinimum, 20, LayoutKind::aid,
        {.feature = 20, .sourceScale = 20'000, .category = VisibilityClass::offshoreAid, .source = ScaleSource::s101},
        ReliefKind::buoy);
    add(symbols, optionalAnchor, optional, 21, LayoutKind::aid,
        {.feature = 21, .fallbackMpp = 6, .category = VisibilityClass::localMark}, ReliefKind::buoy);
    add(soundings, shoalAnchor, shoal, 22, LayoutKind::sounding,
        {.feature = 22, .category = VisibilityClass::sounding}, {}, 2.85F);
    add(soundings, deepAnchor, deep, 22, LayoutKind::sounding,
        {.feature = 23, .category = VisibilityClass::sounding}, {}, 18.4F);
    fixture->tiles.push_back(std::move(symbols));
    fixture->tiles.push_back(std::move(attachments));
    fixture->tiles.push_back(std::move(soundings));
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    renderer.setChartDisplay({});
    const auto flat = snapshot(renderer, close);
    expect(hasColor(flat, channel) && hasColor(flat, activeSector) && !hasColor(flat, local) &&
               !hasColor(flat, flare) && !hasColor(flat, sector) && !hasColor(flat, caption),
           "A lower priority local aid must lose as a group and a visible aid must retain its own sector");
    expect(hasColor(flat, activeCaption), "A visible aid should retain its noncolliding caption");
    expect(hasColor(flat, firstSafety) && hasColor(flat, secondSafety),
           "Overlapping mandatory hazard portrayals must both be drawn");
    expect(hasColor(flat, scamin) && hasColor(flat, scaleMinimum) && hasColor(flat, optional),
           "Scale-eligible features must appear at close range");
    expect(hasColor(flat, shoal) && !hasColor(flat, deep) && renderer.visibilityReport().soundingDensityRejected == 1,
           "Sounding density should preserve the original least depth before screen collisions");

    // Range rings and a course line over them hide none of these symbols.
    const auto ring = color(7, 11, 250);
    const auto middle = toGeographic(close.center);
    const OverlayPolicy critical{.pickable = false, .zOrder = 1, .safetyCritical = true};
    renderer.applyOverlayBatch({{{1, OverlayCircle{middle, 1000}, {ring}, critical},
                                 {2, OverlayPolyline{{toGeographic({-1200, -900}), toGeographic({1200, 900})}}, {ring}, critical}}, {}});
    const auto ringed = snapshot(renderer, close);
    expect(hasColor(ringed, ring), "The range ring was not drawn");
    for (const auto symbol : {channel, activeSector, activeCaption, firstSafety, secondSafety, scamin, scaleMinimum, optional, shoal})
        expect(hasColor(ringed, symbol), "A range ring or a course line hid a symbol of the chart");
    renderer.applyOverlayBatch({{}, {1, 2}});
    snapshot(renderer, close);

    const auto picked = [&](View view, Point anchor) {
        return renderer.pick(logicalPixelAtProjected(view, viewBasis(view), {width, height}, anchor), 0).chartFeatures;
    };
    const auto primary = picked(close, channelAnchor);
    const auto captionHit = picked(close, activeCaptionAnchor);
    const auto shallowHit = picked(close, shoalAnchor);
    expect(primary.size() == 1 && primary.front().ordinal == 10 && picked(close, localAnchor).empty() &&
               picked(close, captionAnchor).empty() && picked(close, deepAnchor).empty() &&
               shallowHit.size() == 1 && shallowHit.front().sounding &&
               shallowHit.front().sounding->encodedDepth == 2.85F,
           "Graphical picking must report only admitted features and the exact sounding value");
    expect(captionHit.size() == 1 && captionHit.front().ordinal == 23,
           "The winning aid's caption must retain its original feature identity when picked");

    auto panned = close;
    panned.center.x += 35;
    panned.rotation = 24;
    expect(!hasColor(snapshot(renderer, panned), local), "Panning and rotation must retain collision ordering");
    panned.tilt = 72;
    const auto relief = snapshot(renderer, panned);
    expect(hasColor(relief, channel) && !hasColor(relief, local) && !hasColor(relief, shoal) &&
               hasColor(relief, firstSafety) && hasColor(relief, secondSafety),
           "Relief must share group priorities while retaining its sounding restriction and safety marks");

    auto transition = close;
    transition.metersPerPixel = 6.5;
    expect(hasColor(snapshot(renderer, transition), optional), "Optional visibility should survive a small zoom out");
    const auto standard = snapshot(renderer, wide);
    expect(!hasColor(standard, optional) && !hasColor(standard, scamin) && !hasColor(standard, scaleMinimum),
           "Wide views must apply both explicit scale limits and an optional semantic limit");
    expect(!hasColor(snapshot(renderer, transition), optional), "Approaching a limit from outside should avoid flicker");

    snapshot(renderer, wide);
    const auto uploads = renderer.geometryActivity().chartUploads;
    renderer.setChartDisplay({.visibility = {.mode = DeclutterMode::full}});
    const auto full = snapshot(renderer, wide);
    expect(hasColor(full, optional) && !hasColor(full, scamin) && !hasColor(full, scaleMinimum) &&
               renderer.geometryActivity().chartUploads == uploads && picked(wide, sourceAnchor).empty(),
           "Full mode should reveal optional details from resident meshes and still honor producer restrictions");

    renderer.inspectVisibility({sourceAnchor.x / wide.metersPerPixel, sourceAnchor.y / wide.metersPerPixel});
    snapshot(renderer, wide);
    expect(std::ranges::find(renderer.visibilityFindings(), VisibilityCause::sourceScamin, &VisibilityFinding::cause) !=
               renderer.visibilityFindings().end(), "Visibility diagnostics should identify a rejected producer SCAMIN");

    renderer.setChartDisplay({.visibility = {.mode = DeclutterMode::overview}});
    const auto overview = snapshot(renderer, wide);
    expect(!hasColor(overview, optional) && hasColor(overview, firstSafety) && hasColor(overview, secondSafety) &&
               renderer.geometryActivity().chartUploads == uploads,
           "Overview changes optional presentation without hiding mandatory features or uploading resident geometry");
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testAidsOverRoutingNames(chart::Renderer& renderer,
                              const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto lateralInk = color(38, 171, 64);
    constexpr auto fixedNameInk = color(203, 87, 41);
    constexpr auto specialInk = color(222, 201, 37);
    constexpr auto movableNameInk = color(91, 48, 187);
    constexpr auto secondLateralInk = color(24, 119, 149);
    constexpr auto areaSymbolInk = color(198, 63, 171);
    constexpr View close{{}, 4};
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "ROUTING-NAMES";
    fixture->bounds = {-1250, -720, 1250, 720};
    fixture->generation = generation;
    auto& marks = fixture->tiles.emplace_back();
    marks.order = 12;
    marks.layer = ChartLayer::symbols;
    std::uint32_t record = 0;
    const auto add = [&](Point anchor, std::uint32_t ink, LayoutKind kind, VisibilityClass category, float limit,
                         bool movable = false) {
        const auto first = static_cast<std::uint32_t>(marks.vertices.size());
        addMarker(marks, anchor, ink);
        marks.markFeature(++record, first);
        // The area names have no parent because their areas draw no symbol.
        marks.markLayout({record, first, 6, 0, kind, movable,
                          {.feature = record, .fallbackMpp = limit, .category = category}});
    };
    // Each pair overlaps by nine pixels. Names come first in chart order.
    add({-700, 0}, fixedNameInk, LayoutKind::name, VisibilityClass::routing, 60);
    add({-640, 0}, lateralInk, LayoutKind::aid, VisibilityClass::channelAid, 20);
    add({0, 0}, movableNameInk, LayoutKind::name, VisibilityClass::routing, 60, true);
    add({60, 0}, specialInk, LayoutKind::symbol, VisibilityClass::localMark, 10);
    add({700, 0}, areaSymbolInk, LayoutKind::symbol, VisibilityClass::routing, 60);
    add({760, 0}, secondLateralInk, LayoutKind::aid, VisibilityClass::channelAid, 20);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    for (const auto mode : {DeclutterMode::standard, DeclutterMode::full}) {
        renderer.setChartDisplay({.visibility = {.mode = mode}});
        const auto image = snapshot(renderer, close);
        expect(hasColor(image, lateralInk) && !hasColor(image, fixedNameInk),
               "A fairway name must not hide a lateral buoy");
        expect(hasColor(image, specialInk) && hasColor(image, movableNameInk),
               "A movable area name must make room for a special-purpose buoy");
        expect(hasColor(image, secondLateralInk) && !hasColor(image, areaSymbolInk),
               "An anchorage symbol must not hide a lateral buoy");
    }
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testAidsBesideHazards(chart::Renderer& renderer,
                           const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto hazardInk = color(207, 58, 133);
    constexpr auto depthInk = color(29, 88, 201);
    constexpr auto buoyInk = color(41, 168, 72);
    constexpr auto nearHazardInk = color(171, 97, 36);
    constexpr auto nearBuoyInk = color(226, 206, 51);
    constexpr auto firstAidInk = color(119, 41, 184);
    constexpr auto secondAidInk = color(31, 157, 163);
    constexpr auto structureInk = color(148, 122, 66);
    constexpr auto lightInk = color(238, 118, 24);
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "AIDS-BESIDE-HAZARDS";
    fixture->bounds = {-1250, -720, 1250, 720};
    fixture->generation = generation;
    const auto add = [](Tile& tile, Point anchor, std::uint32_t id, std::uint32_t ink, VisibilityClass category,
                        float dx = 0, std::uint64_t parent = 0) {
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        addMarker(tile, anchor, ink);
        for (auto& vertex : std::span{tile.vertices.expanded()}.subspan(first)) vertex.offsetX += dx;
        tile.markFeature(id, first);
        tile.markLayout({id, first, 6, 0, isNavigationAid(category) ? LayoutKind::aid : LayoutKind::symbol, false,
                         {.feature = id, .parent = parent, .fallbackMpp = 40, .category = category}});
    };
    constexpr Point hazard{-600, 0};
    auto& marks = fixture->tiles.emplace_back();
    marks.order = 12;
    marks.layer = ChartLayer::symbols;
    add(marks, hazard, 1, hazardInk, VisibilityClass::hazard);
    add(marks, {-540, 0}, 2, buoyInk, VisibilityClass::channelAid);
    // One pixel apart at the close scale.
    add(marks, {100, 0}, 3, nearHazardInk, VisibilityClass::hazard);
    add(marks, {200, 0}, 4, nearBuoyInk, VisibilityClass::offshoreAid);
    add(marks, {700, 0}, 5, firstAidInk, VisibilityClass::channelAid);
    add(marks, {748, 0}, 6, secondAidInk, VisibilityClass::channelAid);
    // A light on an ordinary structure, beside another obstruction.
    add(marks, {0, 400}, 7, hazardInk, VisibilityClass::hazard);
    add(marks, {60, 400}, 8, structureInk, VisibilityClass::localMark);
    add(marks, {60, 400}, 9, lightInk, VisibilityClass::offshoreAid, 8, 8);
    auto& depths = fixture->tiles.emplace_back();
    depths.order = 13;
    depths.layer = ChartLayer::symbols;
    depths.soundingUnit = SoundingUnit::metres;
    add(depths, hazard, 1, depthInk, VisibilityClass::hazard, 10);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    constexpr View close{{}, 4};
    constexpr View wide{{}, 8};
    for (const auto mode : {DeclutterMode::standard, DeclutterMode::full}) {
        renderer.setChartDisplay({.visibility = {.mode = mode}});
        const auto image = snapshot(renderer, close);
        expect(hasColor(image, buoyInk) && hasColor(image, nearBuoyInk),
               "A buoy beside an obstruction must remain visible");
        expect(hasColor(image, hazardInk) && hasColor(image, nearHazardInk) && hasColor(image, depthInk),
               "Showing a buoy must not hide the obstruction or its depth");
        expect(hasColor(image, firstAidInk) && hasColor(image, secondAidInk),
               "Harbour views must show every eligible aid");
        expect(hasColor(image, structureInk) && hasColor(image, lightInk),
               "A light must keep its supporting structure visible beside an obstruction");
        const auto regional = snapshot(renderer, wide);
        expect(hasColor(regional, buoyInk) && hasColor(regional, hazardInk),
               "Hazards must not hide aids on wider views");
        expect((hasColor(regional, firstAidInk) && hasColor(regional, secondAidInk)) == (mode == DeclutterMode::full),
               "Wider standard views should thin overlapping aids, and Full mode should keep them");
    }
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testMostDangerousHazard(chart::Renderer& renderer,
                             const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto deepInk = color(214, 61, 142);
    constexpr auto shoalInk = color(37, 96, 208);
    constexpr auto requiredInk = color(112, 87, 58);
    constexpr auto besideRequiredInk = color(46, 173, 88);
    constexpr auto loneInk = color(158, 52, 193);
    constexpr auto loneDepthInk = color(28, 148, 171);
    constexpr auto nameInk = color(209, 102, 33);
    constexpr auto touchingInk = color(121, 199, 47);
    constexpr auto touchedInk = color(67, 43, 139);
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "MOST-DANGEROUS-HAZARD";
    fixture->bounds = {-1250, -720, 1250, 720};
    fixture->generation = generation;
    const auto add = [](Tile& tile, Point anchor, std::uint32_t id, std::uint32_t ink, VisibilityClass category,
                        float rank, LayoutKind kind = LayoutKind::symbol, float dx = 0, bool mandatory = false) {
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        addMarker(tile, anchor, ink);
        for (auto& vertex : std::span{tile.vertices.expanded()}.subspan(first)) vertex.offsetX += dx;
        tile.markFeature(id, first);
        tile.markLayout({id, first, 6, rank, kind, false,
                         {.feature = id, .fallbackMpp = 100, .category = category, .mandatory = mandatory}});
    };
    constexpr Point lone{0, -400};
    auto& marks = fixture->tiles.emplace_back();
    marks.order = 12;
    marks.layer = ChartLayer::symbols;
    add(marks, {-600, 0}, 1, deepInk, VisibilityClass::hazard, 4.5F);
    add(marks, {-580, 0}, 2, shoalInk, VisibilityClass::hazard, 2);
    add(marks, {600, 0}, 3, requiredInk, VisibilityClass::hazard, 9, LayoutKind::symbol, 0, true);
    add(marks, {640, 0}, 4, besideRequiredInk, VisibilityClass::hazard, 3);
    // These symbols share four of their 24 pixels.
    add(marks, {0, 300}, 7, touchedInk, VisibilityClass::hazard, 1);
    add(marks, {80, 300}, 8, touchingInk, VisibilityClass::hazard, 5);
    add(marks, lone, 5, loneInk, VisibilityClass::hazard, 1);
    add(marks, lone, 6, nameInk, VisibilityClass::routing, 0, LayoutKind::name, 45);
    auto& depths = fixture->tiles.emplace_back();
    depths.order = 13;
    depths.layer = ChartLayer::symbols;
    depths.soundingUnit = SoundingUnit::metres;
    add(depths, lone, 5, loneDepthInk, VisibilityClass::hazard, 1, LayoutKind::symbol, 25);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    for (const auto mode : {DeclutterMode::standard, DeclutterMode::overview, DeclutterMode::full}) {
        renderer.setChartDisplay({.visibility = {.mode = mode}});
        const auto image = snapshot(renderer, {{}, 4});
        expect(hasColor(image, shoalInk) && hasColor(image, deepInk) == (mode == DeclutterMode::full),
               "The shallower of two overlapping hazards must stay, and Full mode must keep both");
        expect(hasColor(image, requiredInk) && hasColor(image, besideRequiredInk),
               "A deeper required hazard must not hide a shallower one");
        expect(hasColor(image, touchedInk) && hasColor(image, touchingInk),
               "Hazards that barely touch must both remain");
        expect(hasColor(image, loneDepthInk) && !hasColor(image, nameInk), "An area name must not hide a hazard's depth");
    }
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testCrowdedHazards(chart::Renderer& renderer,
                        const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto firstInk = color(217, 55, 181);
    constexpr auto secondInk = color(182, 29, 136);
    constexpr auto separateInk = color(105, 53, 182);
    constexpr auto secondBodyInk = color(204, 134, 151);
    constexpr auto shallowInk = color(219, 155, 83);
    constexpr auto shallowFractionInk = color(182, 138, 77);
    constexpr auto deepInk = color(21, 164, 113);
    constexpr auto otherPlacementInk = color(157, 60, 14);
    constexpr Point first{-800, 0};
    constexpr Point second{-620, 0};
    constexpr Point separate{550, 0};
    constexpr Point secondBody{-40, -410};
    constexpr View wide{{}, 13.8};
    constexpr View close{{-650, 0}, 2};
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "CROWDED-HAZARDS";
    fixture->bounds = {-1000, -500, 1000, 1000};
    fixture->generation = generation;
    auto& symbols = fixture->tiles.emplace_back();
    symbols.order = 10;
    symbols.layer = ChartLayer::symbols;
    const auto mark = [](Tile& tile, Point anchor, std::uint32_t id, std::uint32_t ink, float depth = 0,
                         float dx = 0, float dy = 0, std::uint64_t feature = 0) {
        const auto firstVertex = static_cast<std::uint32_t>(tile.vertices.size());
        addMarker(tile, anchor, ink);
        for (auto& vertex : std::span{tile.vertices.expanded()}.subspan(firstVertex)) {
            vertex.offsetX += dx;
            vertex.offsetY += dy;
        }
        tile.markFeature(id, firstVertex);
        const float limit = tile.soundingUnit == SoundingUnit::metres ? 20 : 0;
        tile.markLayout({id, firstVertex, 6, depth, LayoutKind::symbol, false,
                         {.feature = feature ? feature : id, .compilationMpp = limit,
                          .category = VisibilityClass::hazard, .mandatory = true}});
    };
    mark(symbols, first, 1, firstInk);
    mark(symbols, second, 2, secondInk);
    mark(symbols, separate, 3, separateInk);
    mark(symbols, secondBody, 4, secondBodyInk, 0, 0, 0, 1);
    auto& depths = fixture->tiles.emplace_back();
    depths.order = 12;
    depths.layer = ChartLayer::symbols;
    depths.soundingUnit = SoundingUnit::metres;
    mark(depths, first, 1, shallowInk, 2, 25, 47);
    mark(depths, first, 1, shallowFractionInk, 2, 37, 47);
    mark(depths, second, 2, deepInk, 20, 12, 47);
    mark(depths, separate, 1, otherPlacementInk, 2);

    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    renderer.setChartDisplay({});
    const auto pick = [&](View view, Point point, double dx = 0) {
        auto pixel = logicalPixelAtProjected(view, viewBasis(view), {width, height}, point);
        pixel.x += dx;
        return renderer.pick(pixel, 0).chartFeatures;
    };
    const auto standard = snapshot(renderer, wide);
    expect(renderer.visibilityReport().compactedHazards == 2 && renderer.visibilityReport().mandatoryAnnotations == 4,
           "Touching required bodies should compact independently of a second position for the same feature");
    expect(hasColor(standard, firstInk) && hasColor(standard, secondInk) && hasColor(standard, separateInk) &&
               hasColor(standard, secondBodyInk) &&
               hasColor(standard, shallowInk) && hasColor(standard, shallowFractionInk) &&
               !hasColor(standard, deepInk) && !hasColor(standard, otherPlacementInk),
           "Depth readouts should compete as complete groups at each anchor while their required bodies remain");
    expect(!pick(wide, first).empty() && !pick(wide, second).empty() && !pick(wide, separate, -10).empty() &&
               pick(wide, first, -10).empty(),
           "Picking should retain each true anchor and use the shown width of a compact marker");
    expect(pick(wide, first).front().symbol, "A pick of a symbol should say so");

    const auto uploads = renderer.geometryActivity().chartUploads;
    const auto detail = snapshot(renderer, close);
    expect(renderer.visibilityReport().compactedHazards == 0 && hasColor(detail, deepInk) &&
               !pick(close, first, -10).empty(),
           "Zooming in should restore full symbol size and expose separated readings");
    expect(snapshot(renderer, wide).rgba == standard.rgba &&
               renderer.geometryActivity().chartUploads == uploads,
           "Returning to the wide view should restore the same layout from resident geometry");
    renderer.setChartDisplay({.visibility = {.soundingDensity = 0.5F}});
    const auto sparse = snapshot(renderer, wide);
    expect(!hasColor(sparse, shallowInk) && !hasColor(sparse, shallowFractionInk) &&
               hasColor(sparse, firstInk) && hasColor(sparse, secondInk),
           "Hazard depths should obey sounding density independently of their required markers");

    renderer.setChartDisplay({.visibility = {.mode = DeclutterMode::full}});
    snapshot(renderer, wide);
    expect(renderer.visibilityReport().compactedHazards == 0 && !pick(wide, first, -10).empty(),
           "Full inspection should retain full-size hazard artwork");
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testHarbourDetailMarks(chart::Renderer& renderer,
                            const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    const auto fixture = std::make_shared<Chart>();
    fixture->name = "HARBOUR-DETAIL";
    fixture->bounds = {-1400, -1000, 4700, 1000};
    fixture->generation = generation;
    auto atlas = std::make_shared<SymbolAtlas>();
    atlas->detailSymbols = {{0.1F, 0.1F, SymbolAtlas::PointDetail::shoreline},
                            {0.2F, 0.2F, SymbolAtlas::PointDetail::shoreline},
                            {0.3F, 0.3F, SymbolAtlas::PointDetail::hazard}};
    fixture->atlas = std::move(atlas);
    auto& marks = fixture->tiles.emplace_back();
    marks.layer = ChartLayer::symbols;
    constexpr auto squareInk = color(211, 146, 59);
    constexpr auto circleInk = color(15, 159, 157);
    constexpr auto firstWreckInk = color(71, 96, 188);
    constexpr auto secondWreckInk = color(116, 72, 174);
    constexpr auto ordinaryInk = color(130, 158, 68);
    constexpr auto edgeInk = color(83, 150, 191);
    constexpr auto shoreInk = color(105, 106, 89);
    constexpr Point square{-400, 0};
    constexpr Point circle{400, 0};
    constexpr Point ordinary{0, 0};
    const auto add = [&](Point anchor, std::uint32_t id, std::uint32_t ink, float uv, bool required) {
        const auto first = static_cast<std::uint32_t>(marks.vertices.size());
        addMarker(marks, anchor, ink);
        for (auto& vertex : std::span{marks.vertices.expanded()}.subspan(first)) vertex.u = vertex.v = uv;
        marks.markFeature(id, first);
        marks.markLayout({id, first, 6, static_cast<float>(id), LayoutKind::symbol, false,
                          {.feature = id, .category = VisibilityClass::annotation, .mandatory = required}});
    };
    add(square, 1, squareInk, 0.1F, true);
    add(circle, 2, circleInk, 0.2F, true);
    add(ordinary, 3, ordinaryInk, 0.5F, true);
    add({-1000, 450}, 4, firstWreckInk, 0.3F, false);
    add({-590, 450}, 5, secondWreckInk, 0.3F, false);
    add({4554, -250}, 6, edgeInk, 0.1F, true);
    auto& shore = fixture->tiles.emplace_back();
    shore.layer = ChartLayer::coastline;
    shore.bounds = {-1100, -650, 1100, -610};
    for (const auto p : triangles(shore.bounds)) {
        shore.vertices.push_back({static_cast<float>(p.x), static_cast<float>(p.y), 0, 0, shoreInk});
    }

    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    constexpr View wide{{}, 13.8};
    const auto picked = [&](Point anchor, double dx) {
        auto pixel = logicalPixelAtProjected(wide, viewBasis(wide), {width, height}, anchor);
        pixel.x += dx;
        return !renderer.pick(pixel, 0).chartFeatures.empty();
    };
    renderer.setChartDisplay({});
    const auto standard = snapshot(renderer, wide);
    expect(renderer.visibilityReport().compactedShorelinePoints == 2 && hasColor(standard, squareInk) &&
               hasColor(standard, circleInk) && hasColor(standard, shoreInk) && hasColor(standard, edgeInk) &&
               picked(square, 0) && picked(circle, 0) && !picked(square, -11) && !picked(circle, 11) &&
               hasColor(standard, ordinaryInk) && picked(ordinary, -11),
           "Only the designated shoreline point shapes should shrink around their unchanged anchors");
    expect(hasColor(standard, firstWreckInk) && !hasColor(standard, secondWreckInk),
           "Optional wrecks should leave more space around nearby wreck marks");

    renderer.setChartDisplay({.visibility = {.mode = DeclutterMode::full}});
    const auto full = snapshot(renderer, wide);
    expect(renderer.visibilityReport().compactedShorelinePoints == 0 && picked(square, -11) &&
               hasColor(full, firstWreckInk) && hasColor(full, secondWreckInk) && hasColor(full, shoreInk),
           "Full inspection should use standard-size shoreline marks and allow more wreck detail");
    renderer.setChartDisplay({});
    renderer.removeChart(*fixture);
}

void testOffscreenSectorCoverage(chart::Renderer& renderer,
                                 const std::shared_ptr<const chart::DatasetGeneration>& generation,
                                 bool linkedSupport) {
    using namespace chart;
    constexpr auto rayInk = color(212, 73, 117);
    constexpr auto lightInk = color(255, 217, 27);
    constexpr Point lightAnchor{-2100, 0};
    constexpr View close{{}, 4};
    const VisibilityController controller{lightAnchor,
        {.feature = 31, .parent = linkedSupport ? 30U : 0U, .sourceScale = 20'000, .category = VisibilityClass::landfall,
         .source = ScaleSource::s57},
        linkedSupport ? VisibilityMetadata{.feature = 30, .sourceScale = 18'000, .category = VisibilityClass::channelAid,
            .source = ScaleSource::s57} : VisibilityMetadata{}};
    const auto source = std::make_shared<Chart>();
    source->name = linkedSupport ? "PAGED-LINKED-OFFSCREEN-LIGHT" : "OFFSCREEN-LIGHT";
    source->bounds = {-2300, -120, 400, 120};
    source->generation = generation;
    if (linkedSupport) {
        // Both co-located glyph frames are outside this decoded page.
        source->meshPage = ChartMeshPage{{-2000, -120, 400, 120}};
    } else {
        auto& light = source->tiles.emplace_back();
        light.order = 12;
        light.layer = ChartLayer::symbols;
        addMarker(light, lightAnchor, lightInk);
        light.markLayout({31, 0, 6, 0, LayoutKind::aid, false, controller.visibility});
    }
    auto& ray = source->tiles.emplace_back();
    ray.order = 11;
    ray.layer = ChartLayer::symbols;
    ray.origin = {-650, 90};
    ray.bounds = {lightAnchor.x, -8, 200, 8};
    for (const auto point : triangles(ray.bounds)) {
        ray.vertices.push_back({static_cast<float>(point.x - ray.origin.x),
                                static_cast<float>(point.y - ray.origin.y), 0, 0, rayInk});
    }
    ray.markFeature(32, 0);
    ray.markLayout({0, 0, 6, 0, LayoutKind::geometry, false,
                   {.feature = 32, .parent = 31, .category = VisibilityClass::landfall, .dependentGeometry = true}},
                  &controller);
    renderer.addChart(source);
    renderer.setActiveCharts(std::array<const Chart*, 1>{source.get()});
    const auto eligible = snapshot(renderer, close);
    const Point probe{width / 2, height / 2};
    const auto visible = renderer.pick(probe).chartFeatures;
    expect(hasColor(eligible, rayInk) && !hasColor(eligible, lightInk) && visible.size() == 1 &&
               visible.front().ordinal == 31 && !visible.front().symbol,
           "A sector crossing the viewport must draw and pick when its light lies outside the symbol margin");

    const View wide{{1500, 0}, 8};
    expect(!hasColor(snapshot(renderer, wide), rayInk),
           "A visible sector must respect its offscreen light's source scale limit");
    if (linkedSupport) {
        const View supportTooFar{{750, 0}, 5.5};
        expect(!hasColor(snapshot(renderer, supportTooFar), rayInk),
               "A visible sector must respect its offscreen support's separate source scale limit");
    }

    const auto overlayCoverage = [&](std::string name, Bounds bounds) {
        const auto upper = std::make_shared<Chart>();
        upper->name = std::move(name);
        upper->bounds = bounds;
        auto& coverage = upper->tiles.emplace_back();
        coverage.bounds = bounds;
        coverage.layer = ChartLayer::coverage;
        for (const auto point : triangles(bounds)) {
            coverage.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
        }
        renderer.addChart(upper);
        renderer.setActiveCharts(std::array<const Chart*, 2>{source.get(), upper.get()});
        return upper;
    };
    const auto near = overlayCoverage("PARTIAL-SECTOR-COVERAGE", {-180, -90, 120, 90});
    const auto clipped = snapshot(renderer, close);
    expect(hasColor(clipped, rayInk) && pixel(clipped, width / 2, height / 2) == areaColor &&
               renderer.pick(probe).chartFeatures.empty(),
           "An accepted sector must paint below later chart coverage while remaining visible outside it");
    renderer.removeChart(*near);

    const auto upper = overlayCoverage("OFFSCREEN-COVERAGE", {lightAnchor.x - 100, -90, lightAnchor.x + 100, 90});
    expect(!hasColor(snapshot(renderer, close), rayInk) && renderer.pick(probe).chartFeatures.empty(),
           "Higher chart coverage at the offscreen controlling light must hide the lower ray and its pick");
    renderer.removeChart(*upper);
    renderer.removeChart(*source);
    if (linkedSupport) {
        const auto sharedFrame = std::make_shared<Chart>(*source);
        auto& tile = sharedFrame->tiles.front();
        const auto bounds = tile.bounds;
        addMarker(tile, {lightAnchor.x - tile.origin.x, lightAnchor.y - tile.origin.y}, lightInk);
        tile.bounds = bounds;
        tile.markLayout({31, 6, 6, 0, LayoutKind::aid, false, controller.visibility});
        renderer.addChart(sharedFrame);
        renderer.setActiveCharts(std::array<const Chart*, 1>{sharedFrame.get()});
        const auto frame = snapshot(renderer, close);
        expect(hasColor(frame, rayInk) && !hasColor(frame, lightInk),
               "An offscreen light in the sector tile must still use its paged-out support's eligibility");
        renderer.removeChart(*sharedFrame);
    }
}

// Prepared strokes of a light: pairs of near and far corners along the pen.
void addRing(chart::Tile& tile, chart::Point anchor, double radius, std::uint32_t ink, std::uint64_t light) {
    using namespace chart;
    tile.layer = ChartLayer::symbols;
    tile.bounds.include(anchor);
    const auto first = static_cast<std::uint32_t>(tile.vertices.size());
    constexpr int segments = 120;
    const auto corner = [&](int segment, double distance) {
        const auto angle = 2 * std::numbers::pi * segment / segments;
        return Vertex{static_cast<float>(anchor.x), static_cast<float>(anchor.y),
                      static_cast<float>(distance * std::sin(angle)), static_cast<float>(distance * std::cos(angle)),
                      ink, -1, 0.45F, -1000};
    };
    for (int i = 0; i < segments; ++i) {
        const auto a = corner(i, radius - 1.5), b = corner(i, radius + 1.5);
        const auto c = corner(i + 1, radius - 1.5), d = corner(i + 1, radius + 1.5);
        for (const auto& vertex : {a, b, c, b, d, c}) tile.vertices.push_back(vertex);
    }
    const VisibilityMetadata visibility{.feature = light, .category = VisibilityClass::landfall};
    const VisibilityController controller{anchor, visibility, {}};
    tile.markFeature(static_cast<std::uint32_t>(light), first);
    tile.markLayout({0, first, segments * 6, 0, LayoutKind::geometry, false,
                     {.feature = light, .parent = light, .category = VisibilityClass::landfall, .dependentGeometry = true}},
                    &controller);
}

void addLight(chart::Tile& tile, chart::Point anchor, std::uint32_t ink, std::uint64_t light) {
    using namespace chart;
    const auto first = static_cast<std::uint32_t>(tile.vertices.size());
    tile.layer = ChartLayer::symbols;
    addMarker(tile, anchor, ink, ReliefKind::lighthouse);
    tile.markFeature(static_cast<std::uint32_t>(light), first);
    tile.markLayout({static_cast<std::uint32_t>(light), first, 6, 0, LayoutKind::aid, false,
                     {.feature = light, .category = VisibilityClass::landfall}});
}

void testLightRings(chart::Renderer& renderer, const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto ringInk = color(255, 217, 27), lightInk = color(212, 73, 117), buoyInk = color(46, 173, 88);
    const auto shared = std::make_shared<Chart>(testChart());
    auto& fixture = *shared;
    fixture.name = "LIGHT-RINGS";
    fixture.generation = generation;
    auto& ring = fixture.tiles.emplace_back();
    ring.order = 11;
    addRing(ring, {}, 98, ringInk, 41);
    auto& marks = fixture.tiles.emplace_back();
    marks.order = 12;
    addLight(marks, {}, lightInk, 41);
    // At 5 m per pixel this buoy lies on the eastern edge of the ring.
    const auto first = static_cast<std::uint32_t>(marks.vertices.size());
    addMarker(marks, {490, 0}, buoyInk);
    marks.markFeature(7, first);
    marks.markLayout({7, first, 6, 0, LayoutKind::symbol, false, {.feature = 7, .category = VisibilityClass::localMark}});
    renderer.addChart(shared);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});

    const auto image = snapshot(renderer, {{}, 5});
    expect(hasColor(image, buoyInk) && pixel(image, width / 2 + 98, height / 2) == ringInk,
           "No other symbol may cover the ring of a light");
    const auto hits = renderer.pick({width / 2. + 98, height / 2.}).chartFeatures;
    expect(hits.size() == 2 && hits[0].ordinal == 6 && hits[1].ordinal == 40,
           "A symbol under a ring must stay the first hit, before the light of the ring");
    // Shades between the ring and the water smooth both of its edges.
    std::set<std::uint32_t> shades;
    for (int y = height / 2 - 102; y < height / 2 - 40; ++y) {
        for (int x = width / 2 - 90; x < width / 2 - 20; ++x) shades.insert(pixel(image, x, y));
    }
    expect(shades.size() > 20, "The edges of a light ring must be smooth without multisampling");

    // A thin smooth line may not fill any pixel completely.
    const auto onRing = [&](const Raster& frame, int x, int y) {
        const auto ink = pixel(frame, x, y);
        int difference = 0;
        for (const unsigned shift : {0U, 8U, 16U}) {
            difference += std::abs(static_cast<int>((ink >> shift) & 255U) - static_cast<int>((ringInk >> shift) & 255U));
        }
        return difference < 150;
    };
    const auto radius = [&](const Raster& frame) {
        int last = 0;
        for (int y = 14; y < height / 2; ++y) {
            if (onRing(frame, width / 2, height / 2 - y)) last = y;
        }
        return last;
    };
    const View wide{{}, 100};
    const auto alone = radius(snapshot(renderer, wide));
    renderer.removeChart(fixture);
    // A second light 60 pixels away on the wide view.
    auto& other = fixture.tiles.emplace_back();
    other.order = 13;
    addRing(other, {-6'000, 0}, 98, ringInk, 42);
    addLight(other, {-6'000, 0}, lightInk, 42);
    renderer.addChart(shared);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    const auto crowded = radius(snapshot(renderer, wide));
    // Here both the small ring and the symbol of its light are in reach.
    const auto light = renderer.pick({width / 2. + 14, height / 2.}, 20).chartFeatures;
    expect(light.size() == 1 && light[0].ordinal == 40 && std::abs(light[0].position.longitude) < 1e-9,
           "Picking a light must report its symbol rather than its ring");
    expect(std::abs(alone - 98) <= 2 && std::abs(crowded - 18) <= 2,
           "A ring must shrink beside another light on a wide view, and only there");
    // The neighbour still counts just outside the view.
    const auto edge = snapshot(renderer, {{(width / 2 - 40) * 100., 0}, 100});
    int outside = 0;
    for (int y = 25; y < height / 2; ++y) outside += onRing(edge, 40, height / 2 - y);
    expect(onRing(edge, 40, height / 2 - 18) && outside == 0, "A light beyond the edge must keep the ring of its neighbour small");
    expect(std::abs(radius(snapshot(renderer, {{}, 5})) - 98) <= 2, "Close views must keep the catalogue size of a ring");
    renderer.removeChart(fixture);

    // More rings cross one buoy than a pick can return.
    const auto cluster = std::make_shared<Chart>(testChart());
    cluster->name = "RING-CLUSTER";
    cluster->generation = generation;
    auto& rings = cluster->tiles.emplace_back();
    rings.order = 11;
    auto& symbols = cluster->tiles.emplace_back();
    symbols.order = 12;
    addMarker(symbols, {}, buoyInk);
    symbols.markFeature(7, 0);
    symbols.markLayout({7, 0, 6, 0, LayoutKind::symbol, false, {.feature = 7, .category = VisibilityClass::localMark}});
    for (std::uint32_t i = 0; i < 80; ++i) {
        const auto angle = 2 * std::numbers::pi * i / 80;
        const Point anchor{490 * std::cos(angle), 490 * std::sin(angle)};
        addRing(rings, anchor, 98, ringInk, 100 + i);
        addLight(symbols, anchor, lightInk, 100 + i);
    }
    renderer.setChartDisplay({.visibility = {.mode = DeclutterMode::full}});
    renderer.addChart(cluster);
    renderer.setActiveCharts(std::array<const Chart*, 1>{cluster.get()});
    snapshot(renderer, {{}, 5});
    const auto crossed = renderer.pick({width / 2., height / 2.});
    expect(crossed.truncated && crossed.chartFeatures.size() == 64 && crossed.chartFeatures[0].ordinal == 6,
           "Rings must not crowd the symbol beneath them out of a pick");
    renderer.setChartDisplay({});
    renderer.removeChart(*cluster);
}

void testAidPastFinerChartScale(chart::Renderer& renderer,
                                const std::shared_ptr<const chart::DatasetGeneration>& generation) {
    using namespace chart;
    constexpr auto coastalInk = color(212, 73, 117);
    constexpr auto ringInk = color(255, 217, 27);
    constexpr auto harbourInk = color(46, 173, 88);
    constexpr Bounds area{-16'000, -10'000, 16'000, 10'000};
    const auto light = [](std::uint32_t denominator, VisibilityClass category = VisibilityClass::landfall) {
        return VisibilityMetadata{.feature = 41, .sourceScale = denominator, .category = category,
                                  .source = denominator ? ScaleSource::s57 : ScaleSource::none};
    };
    const auto addLight = [&](Chart& target, Point anchor, std::uint32_t ink, const VisibilityMetadata& visibility) {
        auto& tile = target.tiles.emplace_back();
        tile.order = 12;
        tile.layer = ChartLayer::symbols;
        addMarker(tile, anchor, ink);
        tile.markFeature(41, 0);
        tile.markLayout({41, 0, 6, 0, LayoutKind::aid, false, visibility});
    };
    const auto coastal = std::make_shared<Chart>();
    coastal->name = "COASTAL-LIGHT";
    coastal->bounds = area;
    coastal->generation = generation;
    addLight(*coastal, {}, coastalInk, light(1'000'000));
    // Part of the light's ring, 60 pixels from it at any scale.
    auto& ring = coastal->tiles.emplace_back();
    ring.order = 11;
    ring.layer = ChartLayer::symbols;
    ring.bounds = {0, 0, 0, 0};
    for (const auto point : triangles({52, -8, 68, 8})) {
        ring.vertices.push_back({0, 0, static_cast<float>(point.x), static_cast<float>(point.y), ringInk, -1, 1, -1000});
    }
    ring.markFeature(42, 0);
    const VisibilityController controller{{}, light(1'000'000), {}};
    ring.markLayout({0, 0, 6, 0, LayoutKind::geometry, false,
                    {.feature = 42, .parent = 41, .category = VisibilityClass::landfall, .dependentGeometry = true}},
                    &controller);
    renderer.addChart(coastal);

    const Point onLight{width / 2., height / 2.}, onRing{width / 2. + 60, height / 2.};
    const auto check = [&](std::string name, Point anchor, const VisibilityMetadata& visibility, double metresPerPixel,
                           bool harbourLight, bool coastalLight, const char* message) {
        const auto harbour = std::make_shared<Chart>();
        harbour->name = std::move(name);
        harbour->bounds = area;
        harbour->generation = generation;
        auto& coverage = harbour->tiles.emplace_back();
        coverage.order = coverageTileOrder;
        coverage.bounds = area;
        coverage.layer = ChartLayer::coverage;
        for (const auto point : triangles(area)) {
            coverage.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
        }
        addLight(*harbour, anchor, harbourInk, visibility);
        renderer.addChart(harbour);
        renderer.setActiveCharts(std::array<const Chart*, 2>{coastal.get(), harbour.get()});
        const auto image = snapshot(renderer, {{}, metresPerPixel});
        expect(hasColor(image, areaColor) && hasColor(image, harbourInk) == harbourLight &&
               hasColor(image, coastalInk) == coastalLight && hasColor(image, ringInk) == coastalLight, message);
        const auto lightPick = renderer.pick(onLight).chartFeatures, ringPick = renderer.pick(onRing).chartFeatures;
        expect(lightPick.size() == std::size_t{harbourLight || coastalLight} && ringPick.size() == std::size_t{coastalLight},
               "A light must be pickable exactly where it is drawn");
        renderer.removeChart(*harbour);
    };
    check("HARBOUR-IN-SCALE", {}, light(100'000), 20, true, false, "A finer chart must show its own copy of a light");
    check("HARBOUR-PAST-SCALE", {30, 0}, light(100'000), 40, false, true,
          "A light past the scale limit of a finer chart must come from the coarser chart, with its ring");
    check("HARBOUR-UNLIMITED", {}, light(0), 40, true, false, "Two charts must not both draw a light");
    check("HARBOUR-ELSEWHERE", {4'000, 0}, light(100'000), 40, false, false,
          "A light the finer chart does not have must stay hidden");
    check("HARBOUR-MINOR", {}, light(100'000, VisibilityClass::localMark), 40, false, false,
          "A minor mark of the finer chart must not bring back a coarser light");
    renderer.removeChart(*coastal);
}

void testAnnotationPriorityAtCapacity(chart::Renderer& renderer) {
    using namespace chart;
    constexpr std::uint32_t capacity = 65'536;
    constexpr auto local = color(81, 125, 33);
    constexpr auto landfall = color(174, 57, 211);
    constexpr auto hazard = color(222, 60, 40);
    Chart fixture;
    fixture.name = "ANNOTATION-CAPACITY";
    fixture.bounds = {-300, -300, 300, 300};
    auto& symbols = fixture.tiles.emplace_back();
    symbols.order = 12;
    symbols.layer = ChartLayer::symbols;
    symbols.vertices.reserve((capacity + 2) * 3);
    symbols.layoutRanges.reserve(capacity + 2);
    const auto add = [&](std::uint32_t id, Point anchor, std::uint32_t ink, VisibilityClass category,
                        bool mandatory = false) {
        constexpr std::array offsets{Point{-8, -8}, Point{8, -8}, Point{0, 8}};
        const auto first = static_cast<std::uint32_t>(symbols.vertices.size());
        symbols.bounds.include(anchor);
        for (const auto offset : offsets) {
            symbols.vertices.push_back({static_cast<float>(anchor.x), static_cast<float>(anchor.y),
                                       static_cast<float>(offset.x), static_cast<float>(offset.y), ink});
        }
        symbols.markLayout({id, first, 3, 0, LayoutKind::symbol, false,
                           {.feature = id, .category = category, .mandatory = mandatory}});
    };
    for (std::uint32_t i = 1; i <= capacity; ++i) add(i, {}, local, VisibilityClass::localMark);
    add(capacity + 1, {}, landfall, VisibilityClass::landfall);
    add(capacity + 2, {150, 0}, hazard, VisibilityClass::hazard, true);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    const auto image = snapshot(renderer, {{}, 1});
    expect(hasColor(image, landfall) && !hasColor(image, local) && hasColor(image, hazard),
           "At capacity, a later high-priority aid must win over local marks and safety must remain visible");
    renderer.removeChart(fixture);
}

void testPresentedPicking(chart::Renderer& renderer, SDL_Window* window) {
    using namespace chart;
    auto temporary = (std::filesystem::temp_directory_path() / "chart-pick-XXXXXX").string();
    if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create chart picking test directory");
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{temporary};

    auto source = testChart();
    source.name = "PAGED1";
    source.bounds = {worldWidth * 0.5 - 400, -400, worldWidth * 0.5 + 6400, 400};
    source.tiles.clear();
    const auto generation = std::make_shared<DatasetGeneration>(temporary,
        DatasetVersionRef{"synthetic", "cell", std::string(64, 'd')}, "fixture.sqlite");
    Tile soundings;
    soundings.origin = {worldWidth * 0.5, 0};
    soundings.layer = ChartLayer::soundings;
    soundings.order = 12;
    addMarker(soundings, {20, 10}, soundingColor);
    soundings.markFeature(26, 0, 4.6F);
    addMarker(soundings, {140, -80}, soundingColor);
    soundings.markFeature(26, 6, 9.2F);
    soundings.bounds.west += soundings.origin.x;
    soundings.bounds.east += soundings.origin.x;
    auto distal = soundings;
    distal.origin.x += 6000;
    distal.bounds.west += 6000;
    distal.bounds.east += 6000;
    distal.featureRanges.front().record = 27;
    source.tiles.push_back(std::move(soundings));
    source.tiles.push_back(std::move(distal));
    const auto cache = std::filesystem::path(temporary) / "fixture.mesh";
    writeCache(cache, source);
    const auto readPage = [&](double centre) {
        auto page = std::make_shared<Chart>(readCache(cache, nullptr, {},
            {.region = Bounds{centre - 2000, -2000, centre + 2000, 2000}}));
        page->generation = generation;
        expect(page->meshPage.has_value() && page->tiles.size() == 1, "Fixture must produce a viewport mesh page");
        return page;
    };
    auto fixture = readPage(worldWidth * 0.5);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{fixture.get()});
    const Point logicalSize{width, height};
    int drawableWidth{}, drawableHeight{};
    SDL_Vulkan_GetDrawableSize(window, &drawableWidth, &drawableHeight);
    const View view{{-worldWidth * 0.5 + 70, 0}, 1.5, 52, 55};
    const ChartCoordinates coordinates(view, logicalSize,
        {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)});
    const auto firstPoint = toGeographic({worldWidth * 0.5 + 20, 10});
    const auto secondPoint = toGeographic({worldWidth * 0.5 + 140, -80});
    snapshot(renderer, view);
    const auto first = renderer.pick(coordinates.screenAtGeo(firstPoint));
    const auto second = renderer.pick(coordinates.screenAtGeo(secondPoint, PixelSpace::framebuffer),
                                      2, PixelSpace::framebuffer);
    expect(first.chartFeatures.size() == 1 && second.chartFeatures.size() == 1,
           "Picking should use the drawn world copy and coordinate space");
    expect(first.chartFeatures.front().ordinal == 25 && second.chartFeatures.front().ordinal == 25 &&
           first.chartFeatures.front().sounding && second.chartFeatures.front().sounding &&
           first.chartFeatures.front().sounding->encodedDepth == 4.6F &&
           second.chartFeatures.front().sounding->encodedDepth == 9.2F,
           "A multipoint source record should expose individual displayed depth observations");
    expect(first.chartFeatures.front().position == first.chartFeatures.front().sounding->position &&
           second.chartFeatures.front().position == second.chartFeatures.front().sounding->position,
           "The visible marker should use the plotted sounding anchor in either pixel space");
    const auto beforeHighlight = renderer.geometryActivity();
    constexpr OverlayId selectionId = 801;
    renderer.applyOverlayBatch({{{selectionId, OverlayPaths{{{first.chartFeatures.front().position, secondPoint}}},
        {color(216, 29, 143), 0, 3, 15}, {.pickable = false, .zOrder = 50}}}, {}});
    snapshot(renderer, view);
    const auto afterHighlight = renderer.geometryActivity();
    expect(afterHighlight.chartUploads == beforeHighlight.chartUploads &&
           afterHighlight.overlayUploads > beforeHighlight.overlayUploads &&
           renderer.pick(coordinates.screenAtGeo(firstPoint)).overlays.empty(),
           "Selection feedback should update the overlay without regenerating chart geometry or intercepting picks");
    renderer.applyOverlayBatch({{}, {selectionId}});
    renderer.setChartDisplay({.layers = allChartLayers & ~layerBit(ChartLayer::soundings)});
    snapshot(renderer, view);
    expect(renderer.pick(coordinates.screenAtGeo(firstPoint)).chartFeatures.empty(),
           "The visible-object picker should honor the selected sounding layer");
    renderer.setChartDisplay({});

    const auto upper = std::make_shared<Chart>();
    upper->bounds = {worldWidth * 0.5 - 400, -400, worldWidth * 0.5 + 400, 400};
    Tile fill;
    fill.origin = {worldWidth * 0.5, 0};
    fill.bounds = upper->bounds;
    fill.layer = ChartLayer::coverage;
    for (const auto sample : triangles({-400, -400, 400, 400})) {
        fill.vertices.push_back({static_cast<float>(sample.x), static_cast<float>(sample.y), 0, 0, color(34, 56, 78)});
    }
    upper->tiles.push_back(std::move(fill));
    renderer.addChart(upper);
    renderer.setActiveCharts(std::array<const Chart*, 2>{fixture.get(), upper.get()});
    const auto cursor = coordinates.screenAtGeo(firstPoint);
    snapshot(renderer, view);
    expect(renderer.pick(cursor).chartFeatures.empty(), "An upper chart's painted fill occludes lower features");
    renderer.setChartDisplay({.layers = allChartLayers & ~layerBit(ChartLayer::coverage)});
    snapshot(renderer, view);
    expect(!renderer.pick(cursor).chartFeatures.empty(), "Hidden coverage must not block visible lower geometry");
    renderer.setChartDisplay({});
    renderer.removeChart(*upper);

    Raster raster{fixture->bounds, 1, 1, {255, 31, 27, 0}};
    renderer.setRaster(raster);
    snapshot(renderer, view);
    expect(!renderer.pick(cursor).chartFeatures.empty(), "A transparent NOAA raster pixel allows native picking");
    raster.rgba.back() = 255;
    renderer.setRaster(raster);
    snapshot(renderer, view);
    const auto rasterHit = renderer.pick(cursor);
    expect(rasterHit.rasterCoversChart && rasterHit.chartFeatures.empty(), "An opaque raster pixel occludes chart picks");
    renderer.clearRaster();
    snapshot(renderer, view);

    const auto previousPage = std::weak_ptr<const Chart>(fixture);
    renderer.removeChart(*fixture);
    fixture.reset();
    const auto nextPage = readPage(worldWidth * 0.5 + 6000);
    renderer.addChart(nextPage);
    renderer.setActiveCharts(std::array<const Chart*, 1>{nextPage.get()});
    expect(!previousPage.expired() && !renderer.pick(cursor).chartFeatures.empty(),
           "Page replacement keeps the last presented frame inspectable");
    auto nextView = view;
    nextView.center.x += 6000;
    snapshot(renderer, nextView);
    expect(previousPage.expired(), "A new presentation should release the previous geometry page");
    const ChartCoordinates nextCoordinates(nextView, logicalSize,
        {static_cast<double>(drawableWidth), static_cast<double>(drawableHeight)});
    const auto nextPoint = toGeographic({worldWidth * 0.5 + 6020, 10});
    const auto pickedPage = renderer.pick(nextCoordinates.screenAtGeo(nextPoint));
    expect(pickedPage.chartFeatures.size() == 1 && pickedPage.chartFeatures.front().ordinal == 26 &&
           pickedPage.chartFeatures.front().generation == first.chartFeatures.front().generation,
           "Picking must use the new page's record ordinal while retaining the dataset generation");
    renderer.removeChart(*nextPage);
    expect(first.chartFeatures.front().generation->version().source == "synthetic",
           "A pick should pin its generation after chart removal");
    testScaleDependentPortrayal(renderer, generation);
    testAidsOverRoutingNames(renderer, generation);
    testAidsBesideHazards(renderer, generation);
    testMostDangerousHazard(renderer, generation);
    testCrowdedHazards(renderer, generation);
    testHarbourDetailMarks(renderer, generation);
    testOffscreenSectorCoverage(renderer, generation, false);
    testOffscreenSectorCoverage(renderer, generation, true);
    testAidPastFinerChartScale(renderer, generation);
    testLightRings(renderer, generation);
}

void testFixedColorsAtNight(chart::Renderer& renderer) {
    using namespace chart;
    // A chart with built-in symbols to the west and a scan to the east.
    constexpr auto ink = color(230, 180, 20);
    const auto atlas = std::make_shared<SymbolAtlas>(paletteAtlas(0, 0, color(200, 210, 220)));
    atlas->basic = true;
    auto basic = std::make_shared<Chart>();
    basic->bounds = {-200, -150, 0, 150};
    basic->atlas = atlas;
    Tile tile;
    tile.bounds = basic->bounds;
    for (const auto point : triangles(basic->bounds)) {
        tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, ink});
    }
    basic->tiles.push_back(std::move(tile));
    auto page = std::make_shared<ChartRasterPage>();
    page->raster = {{0, -150, 200, 150}, 1, 1, {250, 200, 100, 255}};
    page->metresPerPixel = 1;
    auto scan = std::make_shared<Chart>();
    scan->inventoryId = "test:scan";
    scan->bounds = page->raster.bounds;
    scan->rasterPage = std::move(page);
    renderer.resetAtlas();
    renderer.addChart(basic);
    renderer.addChart(scan);
    renderer.setActiveCharts(std::array<const Chart*, 2>{basic.get(), scan.get()});
    const auto near = [](std::uint32_t a, std::uint32_t b) {
        for (int shift = 0; shift < 24; shift += 8)
            if (std::abs(int(a >> shift & 255) - int(b >> shift & 255)) > 1) return false;
        return true;
    };
    for (const auto& [palette, chartInk, scanInk, background] :
         {std::tuple{ChartPalette::day, ink, color(250, 200, 100), atlas->background},
          std::tuple{ChartPalette::dusk, color(104, 81, 9), color(113, 90, 45), noDataColor(ChartPalette::dusk)},
          std::tuple{ChartPalette::night, color(41, 32, 4), color(45, 36, 18), noDataColor(ChartPalette::night)},
          std::tuple{ChartPalette::day, ink, color(250, 200, 100), atlas->background}}) {
        renderer.setBasemapPalette(palette);
        const auto image = snapshot(renderer, {{0, 0}, 1, 0, 0});
        expect(near(pixel(image, width / 2 - 100, height / 2), chartInk) &&
               near(pixel(image, width / 2 + 100, height / 2), scanInk) && pixel(image, 5, 5) == background,
               "Scans and built-in symbols should be dimmed at dusk and night");
    }
    renderer.removeChart(*basic);
    renderer.removeChart(*scan);
}

void testChartRasterPages(chart::Renderer& renderer) {
    using namespace chart;
    const double edge = worldWidth * 0.5;
    const Bounds bounds{edge - 250, -170, edge + 250, 170};
    const auto panel = [&](std::string id, std::uint32_t columns, std::vector<std::uint8_t> rgba) {
        auto data = std::make_shared<ChartRasterPage>();
        data->raster = {bounds, columns, 1, std::move(rgba)};
        data->metresPerPixel = 1;
        data->producer = "Fixture hydrographic office";
        auto chart = std::make_shared<Chart>();
        chart->inventoryId = std::move(id);
        chart->bounds = bounds;
        chart->rasterPage = std::move(data);
        renderer.addChart(chart);
        return chart;
    };
    const auto coarse = panel("test:coarse", 1, {29, 101, 185, 255});
    auto fine = panel("test:fine", 2, {232, 76, 40, 255, 0, 0, 0, 0});
    const auto vector = std::make_shared<Chart>();
    vector->bounds = {edge - 50, -80, edge + 50, 80};
    Tile fill;
    fill.bounds = vector->bounds;
    fill.origin = {edge, 0};
    fill.layer = ChartLayer::coverage;
    for (const auto point : triangles({-50, -80, 50, 80})) {
        fill.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
    }
    vector->tiles.push_back(std::move(fill));
    renderer.addChart(vector);
    renderer.setActiveCharts(std::array<const Chart*, 3>{vector.get(), coarse.get(), fine.get()});

    const View view{{-edge, 0}, 1};
    const auto image = snapshot(renderer, view);
    constexpr Point left{width / 2 - 150, height / 2};
    constexpr Point right{width / 2 + 150, height / 2};
    constexpr Point centre{width / 2, height / 2};
    expect(pixel(image, static_cast<int>(left.x), static_cast<int>(left.y)) == color(232, 76, 40) &&
           pixel(image, static_cast<int>(right.x), static_cast<int>(right.y)) == color(29, 101, 185) &&
           pixel(image, static_cast<int>(centre.x), static_cast<int>(centre.y)) == areaColor,
           "Raster pages must paint in order through their cutlines beneath vector coverage");
    const auto selected = renderer.pick(right);
    expect(renderer.pick(left).rasterChart == fine && selected.rasterChart == coarse &&
           selected.chartFeatures.empty() && !selected.rasterCoversChart &&
           !renderer.pick(centre).rasterChart && !renderer.pick({5, 5}).rasterChart,
           "Raster picks must follow visible alpha and ENC priority without exposing vector features");

    const std::weak_ptr<const Chart> prior = fine;
    renderer.removeChart(*fine);
    fine.reset();
    expect(!prior.expired() && renderer.pick(left).rasterChart == prior.lock(),
           "Removing raster residency must preserve the last presented chart for picking");
    snapshot(renderer, view);
    expect(prior.expired() && renderer.pick(left).rasterChart == coarse,
           "Presenting the replacement must release the retired raster and pick the visible chart");
    renderer.removeChart(*vector);
    renderer.removeChart(*coarse);
}

void testChartRasterTiles(chart::Renderer& renderer) {
    using namespace chart;
    const double edge = worldWidth * 0.5;
    const auto tile = [](Bounds bounds, bool left) {
        auto result = std::make_shared<ChartRasterTile>();
        result->bounds = bounds;
        result->raster = {{bounds.west - 60, bounds.south - 60, bounds.east + 60, bounds.north + 60}, 4, 4, {}};
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const auto texel = left ? (x == 0 ? std::array<std::uint8_t, 4>{200, 30, 140, 255}
                                                 : std::array<std::uint8_t, 4>{30, 120, 180, 255})
                                        : (x < 2 ? std::array<std::uint8_t, 4>{230, 100, 30, 255}
                                                 : std::array<std::uint8_t, 4>{0, 0, 0, 0});
                result->raster.rgba.insert(result->raster.rgba.end(), texel.begin(), texel.end());
            }
        }
        return result;
    };
    const auto west = tile({edge - 120, -60, edge, 60}, true);
    const auto east = tile({edge, -60, edge + 120, 60}, false);
    const auto page = [&] {
        auto data = std::make_shared<ChartRasterPage>();
        data->tiles = {west, east};
        auto chart = std::make_shared<Chart>();
        chart->inventoryId = "test:tiled";
        chart->bounds = {edge - 120, -60, edge + 120, 60};
        chart->rasterPage = std::move(data);
        renderer.addChart(chart);
        renderer.setActiveCharts(std::array<const Chart*, 1>{chart.get()});
        return chart;
    };
    const auto first = page();
    const auto count = renderer.geometryActivity();
    const View view{{-edge, 0}, 1};
    const auto image = snapshot(renderer, view);
    const auto cold = renderer.geometryActivity();
    expect(cold.chartRasterUploads - count.chartRasterUploads == 2 &&
           cold.chartRasterUploadBytes - count.chartRasterUploadBytes == 2 * 4 * 4 * 4,
           "Each visible guarded tile must upload exactly once");
    expect(pixel(image, width / 2 - 84, height / 2) == color(30, 120, 180) &&
           pixel(image, width / 2 + 27, height / 2) == color(230, 100, 30) &&
           pixel(image, width / 2 - 142, height / 2) != color(200, 30, 140),
           "Tile quads must sample the guarded texture within the visible interior at the date line");
    expect(renderer.pick({width / 2 - 84, height / 2}).rasterChart == first &&
           renderer.pick({width / 2 + 27, height / 2}).rasterChart == first &&
           !renderer.pick({width / 2 + 99, height / 2}).rasterChart &&
           !renderer.pick({width / 2 - 142, height / 2}).rasterChart,
           "Picking must use visible tile bounds and guarded alpha at the date line");

    renderer.removeChart(*first);
    const auto replacement = page();
    snapshot(renderer, view);
    snapshot(renderer, {{-edge + 500, 0}, 1});
    snapshot(renderer, view);
    expect(renderer.geometryActivity().chartRasterUploads == cold.chartRasterUploads &&
           renderer.pick({width / 2 + 27, height / 2}).rasterChart == replacement,
           "An overlapping replacement page or brief pan must reuse resident tile textures");
    // An opaque tile hides its underlay, but the neighbouring tile has
    // transparent pixels. Its coarse coverage must still upload and pick.
    const auto coarse = std::make_shared<Chart>();
    coarse->inventoryId = "test:underlay";
    coarse->bounds = replacement->bounds;
    auto underlay = std::make_shared<ChartRasterPage>();
    underlay->tiles = {tile(west->bounds, true), tile(east->bounds, true)};
    coarse->rasterPage = underlay;
    renderer.addChart(coarse);
    renderer.setActiveCharts(std::array<const Chart*, 2>{coarse.get(), replacement.get()});
    const auto quilt = snapshot(renderer, view);
    expect(renderer.geometryActivity().chartRasterUploads == cold.chartRasterUploads + 1 &&
           renderer.pick({width / 2 - 84, height / 2}).rasterChart == replacement &&
           renderer.pick({width / 2 + 99, height / 2}).rasterChart == coarse &&
           pixel(quilt, width / 2 + 99, height / 2) == color(30, 120, 180),
           "An opaque upper tile should save an upload without losing coverage through a hole");
    renderer.removeChart(*coarse);
    renderer.removeChart(*replacement);

    auto dual = std::make_shared<Chart>();
    dual->inventoryId = "test:filtered";
    dual->bounds = first->bounds;
    auto data = std::make_shared<ChartRasterPage>();
    data->tiles = {west, east};
    const auto changed = tile(west->bounds, false);
    changed->filtered = true;
    const auto feathered = tile(east->bounds, false);
    feathered->filtered = true;
    data->filteredTiles = {changed, feathered};
    dual->rasterPage = data;
    renderer.addChart(dual);
    renderer.setActiveCharts(std::array<const Chart*, 1>{dual.get()});
    const auto smooth = snapshot(renderer, view);
    expect(pixel(smooth, width / 2 - 108, height / 2) == color(230, 100, 30) &&
           renderer.pick({width / 2 - 108, height / 2}).rasterChart == dual,
           "Filtered page changed registration or picking");
    renderer.showOriginalRaster(true);
    expect(snapshot(renderer, view).rgba == image.rgba, "Original selection did not restore the unmodified frame");
    renderer.showOriginalRaster(false);
    expect(snapshot(renderer, view).rgba == smooth.rgba, "Switching back changed the filtered frame");
    renderer.removeChart(*dual);
}

void testDriverRasterAllocationFailure(chart::Renderer& renderer) {
    using namespace chart;
    constexpr auto rasterColor = color(181, 71, 34);
    const Bounds bounds{-160, -110, 160, 110};
    const View view{{0, 0}, 1};
    const auto raster = std::make_shared<ChartRasterPage>();
    // Larger than the textures before it, whose memory the renderer keeps, so the
    // upload needs the driver.
    constexpr std::uint32_t side = 320;
    raster->raster = {bounds, side, side, {}};
    for (std::uint32_t i = 0; i < side * side; ++i) raster->raster.rgba.insert(raster->raster.rgba.end(), {181, 71, 34, 255});
    const auto chart = std::make_shared<Chart>();
    chart->inventoryId = "test:driver-allocation-failure";
    chart->bounds = bounds;
    chart->rasterPage = raster;
    renderer.setActiveCharts({});
    snapshot(renderer, view);
    renderer.addChart(chart);
    renderer.setActiveCharts(std::array<const Chart*, 1>{chart.get()});

    const auto uploads = renderer.geometryActivity().chartRasterUploads;
    for (const auto result : {VK_ERROR_OUT_OF_DEVICE_MEMORY, VK_ERROR_OUT_OF_HOST_MEMORY}) {
        const auto injected = injectedAllocationCalls;
        struct ResetFault {
            ~ResetFault() { injectedAllocationResult = VK_SUCCESS; }
        } reset;
        injectedAllocationResult = result;
        const auto denied = snapshot(renderer, view);
        expect(injectedAllocationCalls > injected, "The raster upload must reach the Vulkan allocation fault");
        expect(renderer.visibilityReport().resourceLimitedRasterPages == 1 &&
               renderer.geometryActivity().chartRasterUploads == uploads &&
               pixel(denied, width / 2, height / 2) != rasterColor,
               "A driver allocation failure must defer only the raster page");
    }
    const auto admitted = snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedRasterPages == 0 &&
           renderer.geometryActivity().chartRasterUploads == uploads + 1 &&
           pixel(admitted, width / 2, height / 2) == rasterColor,
           "The next frame must present the raster when the driver accepts the allocation");
    renderer.removeChart(*chart);
}

void testPartialChartPage(chart::Renderer& renderer) {
    using namespace chart;
    const auto edge = worldWidth * 0.5;
    const Bounds bounds{edge - 640, -640, edge + 640, 640};
    const auto underlay = std::make_shared<Chart>();
    auto page = std::make_shared<ChartRasterPage>();
    page->raster = {bounds, 1, 1, {40, 120, 180, 255}};
    underlay->bounds = bounds;
    underlay->rasterPage = std::move(page);
    const auto chart = std::make_shared<Chart>();
    chart->bounds = bounds;
    // A cached area triangle spans well beyond the decoded half of the
    // chart. Both the draw and the pick must stop at the page boundary.
    chart->meshPage = ChartMeshPage{{-edge - 640, -640, -edge, 640}, true};
    auto& fill = chart->tiles.emplace_back();
    fill.origin = {edge, 0};
    fill.bounds = bounds;
    fill.order = coverageTileOrder;
    fill.layer = ChartLayer::coverage;
    for (const auto point : triangles({-640, -640, 640, 640})) {
        fill.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
    }
    renderer.addChart(underlay);
    renderer.addChart(chart);
    renderer.setActiveCharts(std::array<const Chart*, 2>{underlay.get(), chart.get()});
    for (const double rotation : {0.0, 40.0, 130.0}) {
        const View view{{-edge, 0}, 1, rotation, 20};
        const ChartCoordinates coordinates(view, {width, height}, {width, height});
        const auto image = snapshot(renderer, view);
        for (const auto x : {-100, 100}) {
            const auto p = coordinates.screenAtGeo(toGeographic({edge + x, 0}));
            const auto ink = pixel(image, static_cast<int>(p.x), static_cast<int>(p.y));
            expect(x < 0 ? ink == areaColor && !renderer.pick(p).rasterChart :
                           ink == color(40, 120, 180) && renderer.pick(p).rasterChart == underlay,
                   "A rotated partial page must draw and pick only decoded coverage across the antimeridian");
        }
    }
    renderer.removeChart(*chart);
    renderer.removeChart(*underlay);
}

void testRasterPanHandoff(chart::Renderer& renderer) {
    using namespace chart;
    const double edge = worldWidth * 0.5;
    const Point size{width, height};
    const View original{{edge - 180, 0}, 1};
    const View panned{{-edge + 20, 0}, 1};
    const auto viewport = noaaViewport(original, size);
    const auto next = noaaViewport(panned, size);
    const Bounds coverage{edge - 600, -height, edge + 600, height};
    const auto sheet = [&](std::string id, unsigned band, Bounds resident, Bounds pixels,
                          std::vector<std::uint8_t> texel) {
        auto chart = std::make_shared<Chart>();
        chart->inventoryId = std::move(id);
        chart->usageBand = band;
        chart->bounds = coverage;
        chart->meshPage = ChartMeshPage{resident, true};
        auto page = std::make_shared<ChartRasterPage>();
        page->raster = {pixels, 1, 1, std::move(texel)};
        page->requestedMetresPerPixel = 1;
        chart->rasterPage = std::move(page);
        return chart;
    };
    const auto overview = sheet("brasil:overview", 2, coverage, coverage, {30, 120, 180, 255});
    const auto coast = sheet("brasil:coast", 3, coverage, coverage, {120, 30, 180, 255});
    const auto oldDetail = sheet("brasil:detail", 5, *viewport.meshViewport->rasterRequired,
        {edge - 500, -height / 2, edge, height / 2}, {230, 100, 30, 255});
    const auto newDetail = sheet("brasil:detail", 5, coverage, coverage, {230, 100, 30, 255});
    const std::array pinned{oldDetail->id()};
    const ChartViewSelection firstSelection{{overview->id()}, {}, 5, {}, false};
    const ChartViewSelection nextSelection{{coast->id(), "US5VECTR"}, {}, 5, {}, false};

    constexpr Point overlap{width / 2 - 50, height / 2};
    constexpr Point retainedCoarse{width / 2 + 60, height / 2};
    constexpr Point exposed{width / 2 + 230, height / 2};
    const auto at = [](const Raster& raster, Point point) {
        return pixel(raster, static_cast<int>(point.x), static_cast<int>(point.y));
    };
    ChartActivation activation;
    const auto add = [&](const std::shared_ptr<Chart>& chart) {
        activation.addResident(*chart);
        renderer.addChart(chart);
    };
    const auto remove = [&](const std::shared_ptr<Chart>& chart) {
        activation.removeResident(*chart);
        renderer.removeChart(*chart);
    };
    const auto update = [&] {
        activation.update();
        renderer.setActiveCharts(activation.plan().drawOrder());
    };
    add(overview);
    add(oldDetail);
    activation.setDesired(desiredCharts(1, viewport, firstSelection, pinned));
    update();
    snapshot(renderer, original);

    // Existing georeferenced pixels are usable beyond the old viewport.
    // New sheets can fill the strip before every replacement is available.
    const auto intermediate = [&](const auto& underlay, auto ink) {
        const auto image = snapshot(renderer, panned);
        expect(at(image, overlap) == color(230, 100, 30) && renderer.pick(overlap).rasterChart == oldDetail &&
               at(image, retainedCoarse) == ink && renderer.pick(retainedCoarse).rasterChart == underlay &&
               at(image, exposed) == ink && renderer.pick(exposed).rasterChart == underlay,
               "A ready sheet must fill the pan strip beneath the overlapping detail, including picks");
    };
    intermediate(overview, color(30, 120, 180));
    activation.setDesired(desiredCharts(2, next, nextSelection, pinned));
    update();
    intermediate(overview, color(30, 120, 180));
    add(coast);
    update();
    intermediate(coast, color(120, 30, 180));

    const View zoomed{panned.center, 2};
    snapshot(renderer, zoomed);
    expect(renderer.pick(exposed).rasterChart == coast,
           "A different zoom should display the best available raster while the replacement loads");
    const auto narrower = noaaViewport(panned, {size.x - 20, size.y});
    activation.setDesired(desiredCharts(3, narrower, nextSelection, pinned));
    update();
    intermediate(coast, color(120, 30, 180));

    activation.markResourceLimited(oldDetail->id(), 3);
    update();
    expect(std::ranges::find(activation.plan().resourceLimited, oldDetail->id()) !=
               activation.plan().resourceLimited.end(),
           "Retryable raster pressure must still be reported to the UI");
    intermediate(coast, color(120, 30, 180));
    remove(oldDetail);
    update();
    expect(at(snapshot(renderer, panned), exposed) == color(120, 30, 180) &&
           renderer.pick(exposed).rasterChart == coast && renderer.pick(overlap).rasterChart == coast,
           "Retiring a memory-limited sheet must leave the available underlay visible");
    add(newDetail);
    update();
    expect(!activation.plan().settled() && at(snapshot(renderer, panned), exposed) == color(230, 100, 30) &&
           renderer.pick(exposed).rasterChart == newDetail &&
           std::ranges::find(activation.plan().charts, overview.get(), &ActiveChart::chart) ==
               activation.plan().charts.end(),
           "A settled raster layer must fill the new strip even while vector coverage is pending");
    remove(newDetail);
    remove(coast);
    remove(overview);
    renderer.setActiveCharts({});
}

void testChartRasterReplacementUnderPressure(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    auto temporary = (std::filesystem::temp_directory_path() / "chart-raster-replacement-XXXXXX").string();
    if (!mkdtemp(temporary.data())) throw std::runtime_error("Cannot create raster replacement test directory");
    struct Cleanup {
        std::filesystem::path directory;
        ~Cleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(directory, ignored);
        }
    } cleanup{temporary};
    const auto generation = [&](char revision) {
        return std::make_shared<DatasetGeneration>(temporary,
            DatasetVersionRef{"synthetic", "sheet", std::string(64, revision)}, "fixture.sqlite");
    };
    constexpr Bounds coverage{-300, -180, 300, 180};
    constexpr Bounds west{coverage.west, coverage.south, 0, coverage.north};
    constexpr Bounds east{0, coverage.south, coverage.east, coverage.north};
    constexpr auto coarseColor = color(234, 100, 33);
    constexpr auto eastColor = color(38, 105, 201);
    const auto tile = [](Bounds bounds, unsigned size, std::array<std::uint8_t, 4> pixel) {
        Raster raster{bounds, size, size, {}};
        raster.rgba.reserve(size * size * pixel.size());
        for (unsigned i = 0; i < size * size; ++i) raster.rgba.insert(raster.rgba.end(), pixel.begin(), pixel.end());
        return std::make_shared<ChartRasterTile>(ChartRasterTile{std::move(raster), bounds, {}});
    };
    const auto sheet = [&](std::shared_ptr<const DatasetGeneration> source,
                           std::vector<std::shared_ptr<const ChartRasterTile>> tiles) {
        auto result = std::make_shared<Chart>();
        result->inventoryId = "peru:synthetic";
        result->bounds = coverage;
        result->generation = std::move(source);
        auto page = std::make_shared<ChartRasterPage>();
        page->tiles = std::move(tiles);
        result->rasterPage = std::move(page);
        return result;
    };
    struct LegacyChartStorage {
        alignas(Chart) std::array<std::byte, sizeof(Chart)> bytes;
    };
    const auto storage = std::make_shared<LegacyChartStorage>();
    const auto legacy = [&](std::array<std::uint8_t, 4> ink) {
        // Reuse the exact chart address to exercise the texture cache's ownership check.
        auto result = std::shared_ptr<Chart>(std::construct_at(reinterpret_cast<Chart*>(storage->bytes.data())),
            [storage](Chart* chart) { std::destroy_at(chart); });
        result->inventoryId = "peru:synthetic";
        result->bounds = coverage;
        result->generation = generation('a');
        auto page = std::make_shared<ChartRasterPage>();
        page->raster = tile(coverage, 4, ink)->raster;
        result->rasterPage = std::move(page);
        return result;
    };
    const auto activate = [&](const std::shared_ptr<const Chart>& chart) {
        renderer.addChart(chart);
        const std::array active{chart.get()};
        renderer.setActiveCharts(active);
    };
    const View before{{0, 0}, 2};
    const View zoomed{{20, 0}, 1};
    constexpr Point leftProbe{width / 2 - 100, height / 2};
    constexpr Point rightProbe{width / 2 + 100, height / 2};
    for (int i = 0; i < 3; ++i) snapshot(renderer, zoomed);
    const auto background = pixel(snapshot(renderer, zoomed), leftProbe.x, leftProbe.y);
    const auto originalUsage = resources.snapshot().gpuBytes;
    auto coarse = legacy({234, 100, 33, 255});
    const std::weak_ptr<const Chart> coarseOwner = coarse;
    activate(coarse);
    expect(pixel(snapshot(renderer, before), rightProbe.x, rightProbe.y) == coarseColor,
           "The initial coarse raster did not cover the view");
    const auto smallUploadBytes = resources.snapshot().gpuBytes - originalUsage;
    for (int i = 0; i < 2; ++i) snapshot(renderer, before);
    const auto warmUsage = resources.snapshot();
    auto pressure = resources.tryReserve(ResourceKind::gpuOther,
        warmUsage.budget.gpuBytes - warmUsage.gpuBytes - smallUploadBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Could not leave room for just the small raster upload");

    // A different lease for the same immutable generation is compatible.
    const auto finer = sheet(generation('a'), {tile(west, 4, {0, 0, 0, 0}), tile(east, 256, {38, 105, 201, 255})});
    renderer.removeChart(*coarse);
    coarse.reset();
    activate(finer);
    const auto uploads = renderer.geometryActivity().chartRasterUploads;
    const auto assertPartial = [&] {
        const auto image = snapshot(renderer, zoomed);
        const auto diagnostics = renderer.visibilityReport();
        expect(diagnostics.resourceLimitedRasterPages == 1 && diagnostics.retainedRasterDraws == 1 &&
               pixel(image, rightProbe.x, rightProbe.y) == coarseColor &&
               renderer.pick(rightProbe).rasterChart == coarseOwner.lock(),
               "A denied raster refinement lost compatible presented coverage or picking");
        expect(pixel(image, leftProbe.x, leftProbe.y) == background && !renderer.pick(leftProbe).rasterChart,
               "The retained raster extended over a ready replacement's neatline");
        expect(renderer.geometryActivity().chartRasterUploads == uploads + 1,
               "The ready raster uploaded more than once while retaining its neighbor");
    };
    assertPartial();
    assertPartial();
    pressure.reset();
    expect(renderer.chartRasterUploadMayRetry(), "Releasing GPU memory did not wake the stationary raster retry");
    expect(pixel(snapshot(renderer, zoomed), rightProbe.x, rightProbe.y) == eastColor &&
           renderer.pick(rightProbe).rasterChart == finer && coarseOwner.expired() &&
           renderer.visibilityReport().retainedRasterDraws == 0,
           "The ready refinement did not replace and release retained raster coverage");

    // The original tiles fit. A larger optional replacement does not.
    // A failed attempt must not mix styles or report lost chart coverage.
    const auto dual = sheet(generation('a'), finer->rasterPage->tiles);
    auto pair = std::make_shared<ChartRasterPage>(*dual->rasterPage);
    auto first = tile(west, 4, {10, 200, 30, 255});
    auto second = tile(east, 256, {10, 200, 30, 255});
    first->filtered = second->filtered = true;
    pair->filteredTiles = {first, second};
    dual->rasterPage = pair;
    renderer.removeChart(*finer);
    activate(dual);
    renderer.showOriginalRaster(true);
    for (int i = 0; i < 3; ++i) snapshot(renderer, zoomed);
    const auto reference = snapshot(renderer, zoomed);
    const auto ready = resources.snapshot();
    pressure = resources.tryReserve(ResourceKind::gpuOther,
        ready.budget.gpuBytes - ready.gpuBytes - smallUploadBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Could not constrain optional raster uploads");
    renderer.showOriginalRaster(false);
    expect(snapshot(renderer, zoomed).rgba == reference.rgba &&
           renderer.visibilityReport().resourceLimitedRasterPages == 0 &&
           renderer.pick(rightProbe).rasterChart == dual,
           "Partial filter admission displaced complete original coverage");
    pressure.reset();
    const auto enhanced = snapshot(renderer, zoomed);
    expect(pixel(enhanced, rightProbe.x, rightProbe.y) == color(10, 200, 30) &&
           pixel(enhanced, leftProbe.x, leftProbe.y) == color(10, 200, 30),
           "A complete filtered replacement did not recover after pressure");
    renderer.removeChart(*dual);

    const auto reused = legacy({206, 29, 133, 255});
    activate(reused);
    expect(pixel(snapshot(renderer, zoomed), rightProbe.x, rightProbe.y) == color(206, 29, 133),
           "A new single-image chart reused raster pixels from a destroyed owner at the same address");

    const auto revised = sheet(generation('b'), {tile(coverage, 512, {20, 230, 10, 255})});
    const auto refinedUsage = resources.snapshot();
    pressure = resources.tryReserve(ResourceKind::gpuOther,
        refinedUsage.budget.gpuBytes - refinedUsage.gpuBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Could not deny the new dataset's raster upload");
    renderer.removeChart(*reused);
    activate(revised);
    snapshot(renderer, zoomed);
    expect(renderer.visibilityReport().resourceLimitedRasterPages == 1 &&
           renderer.visibilityReport().retainedRasterDraws == 0 && !renderer.pick(rightProbe).rasterChart,
           "The renderer silently reused a raster from a superseded dataset generation");
    pressure.reset();
    renderer.removeChart(*revised);

    // A reversal reaches the renderer one frame before the loader can
    // publish its cached page. Reuse the upload only for the same edition.
    const auto paged = [&](char revision, Bounds region, double scale, auto pixels) {
        auto chart = sheet(generation(revision), {pixels});
        auto bitmap = std::make_shared<ChartRasterPage>(*chart->rasterPage);
        bitmap->requestedMetresPerPixel = bitmap->metresPerPixel = scale;
        chart->rasterPage = std::move(bitmap);
        chart->meshPage = ChartMeshPage{region, true};
        return chart;
    };
    const auto overviewTile = tile(coverage, 4, {234, 100, 33, 255});
    auto wide = paged('c', coverage, 2, overviewTile);
    auto preview = std::make_shared<ChartRasterPage>(*wide->rasterPage);
    preview->requestedMetresPerPixel = 1;
    wide->rasterPage = std::move(preview);
    activate(wide);
    snapshot(renderer, before);
    renderer.removeChart(*wide);
    wide.reset();
    const auto westTile = tile(west, 4, {38, 105, 201, 255});
    // fitLayout keeps canonical tile columns while page coverage follows
    // the camera. The prior overview must not paint over the west tile.
    const Bounds wrappedWest{west.west + worldWidth, west.south, west.east + worldWidth, west.north};
    auto narrow = paged('c', wrappedWest, 1, westTile);
    activate(narrow);
    for (double shift : {worldWidth, 0.0, -worldWidth}) {
        auto camera = zoomed;
        camera.center.x += shift;
        const auto pan = snapshot(renderer, camera);
        expect(pixel(pan, leftProbe.x, leftProbe.y) == eastColor &&
               pixel(pan, rightProbe.x, rightProbe.y) == coarseColor &&
               renderer.pick(rightProbe).rasterChart == narrow,
               "A coarse preview should fill only the exposed edge in each world copy");
    }
    const auto priorUploads = renderer.geometryActivity().chartRasterUploads;
    expect(pixel(snapshot(renderer, before), rightProbe.x, rightProbe.y) == coarseColor &&
           renderer.geometryActivity().chartRasterUploads == priorUploads &&
           renderer.pick(rightProbe).rasterChart == narrow,
           "Reversing a zoom must draw and pick the uploaded page without another upload");
    renderer.removeChart(*narrow);
    auto changed = paged('d', west, 1, tile(west, 4, {38, 105, 201, 255}));
    activate(changed);
    expect(pixel(snapshot(renderer, before), rightProbe.x, rightProbe.y) != coarseColor &&
           !renderer.pick(rightProbe).rasterChart, "A previous edition leaked through a partially loaded sheet");
    renderer.removeChart(*changed);
    renderer.setActiveCharts({});
}

void testVectorAdmissionAfterRasterPan(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View rasterView{{0, 0}, 1};
    const View vectorView{{2000, 0}, 1};
    constexpr auto geometry = static_cast<std::size_t>(ResourceKind::gpuGeometry);
    for (int i = 0; i < 3; ++i) snapshot(renderer, vectorView);
    const auto baseline = resources.snapshot().bytes[geometry];

    auto vectorChart = std::make_shared<Chart>();
    vectorChart->bounds = {1950, -50, 2050, 50};
    auto& fill = vectorChart->tiles.emplace_back();
    fill.bounds = vectorChart->bounds;
    fill.origin = vectorView.center;
    fill.layer = ChartLayer::coverage;
    // Exceed a normal geometry page without adding any fragment work.
    fill.vertices.resize(150'000);
    for (const auto point : triangles({-50, -50, 50, 50})) {
        fill.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
    }
    const std::array<const Chart*, 1> vectorOnly{vectorChart.get()};
    const auto showVector = [&] {
        renderer.addChart(vectorChart);
        renderer.setActiveCharts(vectorOnly);
        return snapshot(renderer, vectorView);
    };
    expect(pixel(showVector(), width / 2, height / 2) == areaColor, "Fixture vector geometry did not paint");
    renderer.removeChart(*vectorChart);
    // Warm staging for both frame slots on devices whose geometry uses a copy.
    snapshot(renderer, vectorView);
    snapshot(renderer, vectorView);
    expect(resources.snapshot().bytes[geometry] == baseline, "Fixture vector allocation was not retired");
    showVector();
    const auto warmGeometry = resources.snapshot().bytes[geometry];
    expect(warmGeometry > baseline, "Fixture did not require a new geometry allocation");
    renderer.removeChart(*vectorChart);

    auto raster = std::make_shared<Chart>();
    auto page = std::make_shared<ChartRasterPage>();
    for (const auto bounds : {Bounds{-120, -60, 0, 60}, Bounds{0, -60, 120, 60}}) {
        constexpr std::uint32_t side = 512;
        page->tiles.push_back(std::make_shared<ChartRasterTile>(ChartRasterTile{
            {bounds, side, side, std::vector<std::uint8_t>(side * side * 4, 255)}, bounds, {}}));
        raster->bounds.merge(bounds);
    }
    raster->rasterPage = std::move(page);
    renderer.addChart(raster);
    const std::array<const Chart*, 1> rasterOnly{raster.get()};
    renderer.setActiveCharts(rasterOnly);
    for (int i = 0; i < 3; ++i) snapshot(renderer, rasterView);
    const auto uploads = renderer.geometryActivity().chartRasterUploads;
    const auto account = resources.snapshot();
    expect(account.bytes[geometry] == baseline && account.budget.gpuBytes - account.gpuBytes >= warmGeometry - baseline,
           "Fixture did not isolate inactive textures from the geometry budget");
    auto pressure = resources.tryReserve(ResourceKind::gpuOther,
        account.budget.gpuBytes - account.gpuBytes - (warmGeometry - baseline) + 1, Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture did not leave the geometry allocation one byte short");

    const auto image = showVector();
    expect(pixel(image, width / 2, height / 2) == areaColor && renderer.visibilityReport().resourceLimitedTiles == 0,
           "Inactive raster tiles blocked visible vector geometry after the pan");
    renderer.removeChart(*vectorChart);
    pressure.reset();
    renderer.setActiveCharts(rasterOnly);
    snapshot(renderer, rasterView);
    expect(renderer.geometryActivity().chartRasterUploads == uploads + 1,
           "Vector admission should reclaim only the raster texture it needs");
    renderer.removeChart(*raster);
}

void testCriticalRasterAdmission(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 2, 0, 0};
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    const auto raster = [](double x) {
        auto image = std::make_shared<OverlayImage>(OverlayImage{4, 4, std::vector<std::uint8_t>(64, 255)});
        return OverlayRaster{std::move(image), {toGeographic({x - 35, 35}), toGeographic({x + 35, 35}),
                                               toGeographic({x - 35, -35}), toGeographic({x + 35, -35})}};
    };
    renderer.applyOverlayBatch({{{511, OverlayPoint{toGeographic({0, 150})}, {}, {}}}, {}});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
    const auto geometry = resources.snapshot();

    renderer.applyOverlayBatch({{{512, raster(-150), {}, {}}}, {}});
    snapshot(renderer, view);
    const auto withTexture = resources.snapshot();
    expect(withTexture.gpuBytes > geometry.gpuBytes, "The fixture must measure a Vulkan texture allocation");
    renderer.applyOverlayBatch({{}, {512}});
    for (int i = 0; i < 2; ++i) snapshot(renderer, view);
    expect(resources.snapshot().gpuBytes == geometry.gpuBytes, "The fixture must drain retired texture allocations");

    auto pressure = resources.tryReserve(ResourceKind::gpuOther, geometry.budget.gpuBytes - withTexture.gpuBytes);
    expect(pressure.has_value(), "The fixture must leave room for exactly one overlay texture");
    renderer.applyOverlayBatch({{
        {512, raster(-150), {}, {}},
        {513, raster(150), {}, {.safetyCritical = true}}
    }, {}});
    snapshot(renderer, view);
    const auto criticalHits = renderer.pickOverlays(coordinates.screenAtProjected({150, 0}));
    expect(renderer.visibilityReport().resourceLimitedOverlays == 1 &&
               renderer.pickOverlays(coordinates.screenAtProjected({-150, 0})).empty() &&
               criticalHits.size() == 1 && criticalHits.front().id == 513,
           "When only one raster texture fits, the safety-critical overlay must draw and receive hits");
    renderer.applyOverlayBatch({{}, {511, 512, 513}});
}

void testOverlayReplacementUnderPressure(chart::Renderer& renderer,
                                         const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 2, 0, 0};
    const Point logical{width, height};
    const ChartCoordinates coordinates(view, logical, logical);
    // Allocate both frame buffers before measuring the texture footprint, and
    // drain unrelated textures left by preceding fixtures.
    renderer.applyOverlayBatch({{{851, OverlayPoint{toGeographic({0, 200})}, {}, {}}}, {}});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
    const auto geometry = resources.snapshot();
    constexpr std::uint32_t side = 64;
    constexpr auto firstColor = color(235, 35, 65);
    constexpr auto nextColor = color(25, 225, 145);
    const auto replace = [&](std::uint32_t ink) {
        auto image = std::make_shared<OverlayImage>();
        image->width = image->height = side;
        image->rgba.resize(side * side * 4);
        for (std::size_t p = 0; p < image->rgba.size(); p += 4) {
            image->rgba[p] = ink & 0xff;
            image->rgba[p + 1] = (ink >> 8) & 0xff;
            image->rgba[p + 2] = (ink >> 16) & 0xff;
            image->rgba[p + 3] = 255;
        }
        const std::weak_ptr<const OverlayImage> owner = image;
        const OverlayRaster raster{std::move(image), {
            coordinates.geoAtScreen({260, 160}), coordinates.geoAtScreen({380, 160}),
            coordinates.geoAtScreen({260, 240}), coordinates.geoAtScreen({380, 240})}};
        expect(renderer.applyOverlayBatch({{{852, raster, {}, {}}}, {851}}).rejected.empty(),
               "Texture replacement was rejected before GPU admission");
        return owner;
    };
    const auto previousImage = replace(firstColor);
    expect(pixel(snapshot(renderer, view), width / 2, height / 2) == firstColor,
           "The original overlay texture did not draw");
    // Include its upload staging and palette in the available budget. A warmed
    // texture releases staging, so that same allowance fits one complete new
    // texture upload, but cannot retain both old and new textures together.
    const auto firstUpload = resources.snapshot();
    expect(firstUpload.gpuBytes > geometry.gpuBytes, "Fixture did not allocate an overlay texture");
    for (int i = 0; i < 2; ++i) snapshot(renderer, view);
    expect(resources.snapshot().gpuBytes < firstUpload.gpuBytes,
           "Fixture did not retire the original texture upload staging");
    auto pressure = resources.tryReserve(ResourceKind::gpuOther,
        firstUpload.budget.gpuBytes - firstUpload.gpuBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture could not leave room for one complete texture upload");
    const auto uploads = renderer.geometryActivity().overlayImageUploadBytes;
    const auto replacementImage = replace(nextColor);
    expect(!previousImage.expired(), "Replacing an overlay discarded the last presented CPU image too early");

    const auto replacement = snapshot(renderer, view);
    expect(pixel(replacement, width / 2, height / 2) == nextColor,
           "A tight GPU budget omitted or reused the old overlay on its first replacement frame");
    expect(renderer.visibilityReport().resourceLimitedOverlays == 0 && renderer.unavailableOverlays().empty(),
           "A successfully replaced overlay was reported as unavailable");
    expect(renderer.geometryActivity().overlayImageUploadBytes == uploads + side * side * 4,
           "Replacement pixels were not uploaded exactly once");
    expect(previousImage.expired() && !replacementImage.expired(),
           "The texture cache retained obsolete CPU image ownership after replacement presentation");
    pressure.reset();
    renderer.applyOverlayBatch({{}, {852}});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
    expect(replacementImage.expired(), "Removed overlay image ownership was retained");
}

void testPresentedOverlayAvailability(chart::Renderer& renderer,
                                      const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 2, 0, 0};
    const auto baseline = snapshot(renderer, view);
    constexpr OverlayId labelId = 861;
    expect(renderer.applyOverlayBatch({{{labelId,
        OverlayAnnotation{{40, 80}, "Inspectable chart note", true, 300},
        {color(255, 255, 255), 0, 1, 15}, {.pickable = false}}}, {}}).rejected.empty(),
        "The label fixture should pass source admission before rasterization");
    expect(renderer.unavailableOverlays().empty(), "An unpresented update changed the availability snapshot");

    const auto before = resources.snapshot();
    auto pressure = resources.tryReserve(ResourceKind::preparation,
        before.budget.temporaryBytes - before.temporaryBytes, Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture could not deny the label's temporary raster allocation");
    expect(snapshot(renderer, view).rgba == baseline.rgba,
           "A label whose raster allocation was denied unexpectedly rendered");
    const auto unavailable = renderer.unavailableOverlays();
    expect(std::ranges::find(unavailable, labelId) != unavailable.end(),
           "Projection-time label failure did not reach the presented availability snapshot");
    expect(renderer.visibilityReport().resourceLimitedOverlays == 1,
           "The failed screen label was not included in resource degradation reporting");
    pressure.reset();
    expect(std::ranges::find(renderer.unavailableOverlays(), labelId) != renderer.unavailableOverlays().end(),
           "Availability changed before the recovered label was presented");
    expect(snapshot(renderer, view).rgba != baseline.rgba && renderer.unavailableOverlays().empty(),
           "A failed label did not recover automatically after raster memory became available");
    renderer.applyOverlayBatch({{}, {labelId}});
    for (int i = 0; i < 3; ++i) snapshot(renderer, view);
}

std::shared_ptr<chart::HeightTile> syntheticHeightTile(chart::TerrainTileId id) {
    auto tile = std::make_shared<chart::HeightTile>();
    tile->id = id;
    for (int y = -tile->halo; y <= tile->intervals + tile->halo; ++y) {
        for (int x = -tile->halo; x <= tile->intervals + tile->halo; ++x) {
            const auto position = chart::terrainTileSample(id, x, y);
            const double phase = 2 * std::numbers::pi * position.x / chart::worldWidth;
            const double north = 2 * std::numbers::pi * position.y / chart::worldWidth;
            const auto index = tile->sampleIndex(x, y);
            tile->elevations[index] = static_cast<std::int16_t>(-9000 + std::lround(8000 * std::sin(phase + north)));
            tile->classification[index] = chart::TerrainSurface::water;
        }
    }
    return tile;
}

chart::Raster settledTerrain(chart::Renderer& renderer, chart::View view) {
    for (int attempt = 0; attempt < 100; ++attempt) {
        auto image = snapshot(renderer, view);
        if (!renderer.visibilityReport().terrainTransitionPending) return image;
        SDL_Delay(16);
    }
    throw std::runtime_error("Resident terrain did not finish its CDLOD admission transition");
}

void testGpuHeightTiles(SDL_Window* window) {
    using namespace chart;
    const auto resources = std::make_shared<ResourceManager>();
    Renderer renderer(window, {.samples = 1, .resources = resources});
    View view{{worldWidth / 2, worldWidth / 8}, worldWidth / width / 12, 11, 68};
    view.relief.mode = ReliefPresentation::nautical3d;
    auto standard = view;
    standard.relief.mode = ReliefPresentation::standard;
    const auto flat = snapshot(renderer, standard);
    const auto root = syntheticHeightTile({});
    renderer.setTerrainTiles({root});
    const auto draft = snapshot(renderer, view);
    const auto initialDraws = renderer.visibilityReport().visibleDraftRelief;
    expect(initialDraws >= 2 && draft.rgba != flat.rgba, "Root terrain must span both copies of the antimeridian");
    const auto uploads = renderer.geometryActivity().reliefUploads;

    const auto missing = syntheticHeightTile({1, 1, 0});
    missing->elevations[missing->sampleIndex(10, 10)] = HeightTile::noData;
    renderer.setTerrainTiles({root, missing});
    expect(snapshot(renderer, view).rgba == draft.rgba && renderer.geometryActivity().reliefUploads == uploads,
           "A child with missing height data must keep the parent visible");

    const auto child = syntheticHeightTile({1, 1, 0});
    renderer.setTerrainTiles({root, child});
    const auto usage = resources->snapshot();
    auto pressure = resources->tryReserve(ResourceKind::gpuOther, usage.budget.gpuBytes - usage.gpuBytes - 1024);
    expect(pressure.has_value(), "Could not reserve GPU memory for terrain pressure test");
    expect(snapshot(renderer, view).rgba == draft.rgba && renderer.visibilityReport().resourceLimitedRelief > 0,
           "A denied child upload must leave its resident parent in the presented frame");
    pressure.reset();
    expect(renderer.reliefUploadMayRetry(), "Released GPU memory must allow the visible refinement to retry");
    const auto refined = settledTerrain(renderer, view);
    expect(renderer.geometryActivity().reliefUploads == uploads + 1 && refined.rgba != draft.rgba,
           "A GPU-resident child must improve the independently drawn parent quadrant");
    // A narrow center band straddles the seam between the refined tile and
    // its coarse neighbor across the antimeridian. The terrain must cover it.
    for (unsigned y = height / 2 - 24; y < height / 2 + 24; ++y) {
        for (unsigned x = width / 2 - 8; x < width / 2 + 8; ++x) {
            expect(pixel(refined, x, y) != pixel(flat, x, y), "Mixed LOD exposed a gap at the antimeridian");
        }
    }
    for (int pixels : {-12, -6, 0, 6, 12}) {
        auto moved = view;
        moved.center.x = std::remainder(view.center.x + pixels * view.metersPerPixel, worldWidth);
        const auto wrapped = snapshot(renderer, moved);
        for (int x = width / 2 - 16; x < width / 2 + 16; ++x) {
            expect(pixel(wrapped, x, height / 2) != pixel(flat, x, height / 2),
                   "Panning across the antimeridian must preserve terrain coverage");
        }
    }
    expect(renderer.geometryActivity().reliefUploads == uploads + 1, "Panning must reuse resident height tiles");

    auto shaded = view;
    shaded.tilt = 0;
    shaded.relief.mode = ReliefPresentation::shaded;
    shaded.relief.depthExaggeration = 50;
    shaded.relief.lightAzimuth = 225;
    auto unshaded = shaded;
    unshaded.relief.mode = ReliefPresentation::standard;
    expect(snapshot(renderer, shaded).rgba != snapshot(renderer, unshaded).rgba,
           "Overhead shaded relief must modify the nautical background");
    expect(snapshot(renderer, view).rgba == refined.rgba && renderer.geometryActivity().reliefUploads == uploads + 1,
           "Switching mode or tilt must preserve resident height tiles");

    std::vector<std::shared_ptr<const HeightTile>> narrow;
    TerrainTileId tile{6, 4, 28};
    auto finest = syntheticHeightTile(tile);
    for (int y = 4; y < finest->intervals - 4; ++y) {
        for (int x = 4; x < finest->intervals - 4; ++x) {
            finest->elevations[finest->sampleIndex(x, y)] = 600;
            finest->classification[finest->sampleIndex(x, y)] = TerrainSurface::land;
        }
    }
    narrow.push_back(finest);
    while (tile.zoom > 1) {
        tile = {tile.zoom - 1, tile.x / 2, tile.y / 2};
        narrow.push_back(syntheticHeightTile(tile));
    }
    narrow.push_back(root);
    renderer.setTerrainTiles(std::move(narrow));
    view.center = terrainTileBounds(finest->id).center();
    view.metersPerPixel = 120;
    const auto image = settledTerrain(renderer, view);
    const auto index = (static_cast<std::size_t>(height / 2) * image.width + width / 2) * 4;
    expect(image.rgba[index] > image.rgba[index + 2], "Offscreen fallback edges must not hold back fine visible terrain");

    auto coast = std::make_shared<HeightTile>();
    for (int y = -coast->halo; y <= coast->intervals + coast->halo; ++y) {
        for (int x = -coast->halo; x <= coast->intervals + coast->halo; ++x) {
            const bool land = x > coast->intervals / 2;
            const auto sample = coast->sampleIndex(x, y);
            coast->elevations[sample] = land ? 100 : -300;
            coast->classification[sample] = land ? TerrainSurface::land : TerrainSurface::water;
        }
    }
    const double spacing = worldWidth / HeightTile::intervals;
    view.center = {spacing / 2, 0};
    view.metersPerPixel = spacing / width;
    view.tilt = 0;
    view.rotation = 0;
    const auto landAt = [](const Raster& raster, int x) {
        const auto i = (static_cast<std::size_t>(height / 2) * raster.width + x) * 4;
        return raster.rgba[i] > raster.rgba[i + 2];
    };
    renderer.setTerrainTiles({coast});
    const auto shoreline = settledTerrain(renderer, view);
    expect(!landAt(shoreline, width * 3 / 5) && landAt(shoreline, width * 9 / 10),
           "Coarse shorelines must cross the grid at the interpolated zero elevation");

    auto explicitMaterials = std::make_shared<HeightTile>(*coast);
    for (std::size_t i = 0; i < explicitMaterials->classification.size(); ++i) {
        explicitMaterials->elevations[i] *= -1;
        if (explicitMaterials->classification[i] == TerrainSurface::water) {
            explicitMaterials->classification[i] = TerrainSurface::drying;
        }
    }
    renderer.setTerrainTiles({explicitMaterials});
    const auto chartedShoreline = settledTerrain(renderer, view);
    expect(!landAt(chartedShoreline, width * 3 / 5) && landAt(chartedShoreline, width * 9 / 10),
           "Explicit drying and land material must take precedence over the sign of height");

    // A polygon edge one quarter of a cell from the wet knot must not
    // migrate with changes in the charted depth next to the same pier.
    for (int depth : {2, 30}) {
        auto pier = std::make_shared<HeightTile>(*coast);
        pier->shoreDistances.resize(pier->elevations.size());
        for (std::size_t i = 0; i < pier->elevations.size(); ++i) {
            const bool land = pier->classification[i] == TerrainSurface::land;
            pier->elevations[i] = land ? 0 : -depth;
            pier->shoreDistances[i] = land ? 30 : 10;
        }
        renderer.setTerrainTiles({pier});
        const auto edge = settledTerrain(renderer, view);
        expect(!landAt(edge, width * 23 / 100) && landAt(edge, width * 27 / 100),
               "The charted shoreline moved with water depth");
    }
}

void testInlandPalette(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    View view{{}, worldWidth / HeightTile::intervals / width, 0, 0};
    view.relief.mode = ReliefPresentation::exploration;
    const auto centerColor = [&](TerrainSurface material, std::int16_t heightMetres, float plane) {
        auto tile = uniformHeightTile(heightMetres, material);
        if (plane) tile->shorePlanes.assign(tile->elevations.size(), plane);
        renderer.setTerrainTiles({tile});
        return pixel(settledTerrain(renderer, view), width / 2, height / 2);
    };
    const auto mountain = centerColor(TerrainSurface::land, 4000, 0);
    expect(mountain != centerColor(TerrainSurface::land, 0, 0) &&
           mountain == centerColor(TerrainSurface::land, 4000, 4000),
           "An inland water reference changed the land altitude palette");
    const auto sea = centerColor(TerrainSurface::water, -7, 0);
    expect(sea != centerColor(TerrainSurface::water, 169, 0) &&
           sea == centerColor(TerrainSurface::water, 169, 176),
           "The inland water palette used absolute elevation instead of chart depth");
}

void testLakeBedLighting(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    // Synthetic lake bed at Lake Geneva's latitude. The chart can mark
    // water both above and below the height grid's zero datum.
    const TerrainTileId id{10, 530, 362};
    const auto start = terrainTileSample(id, 16, 16);
    const auto step = terrainTileSample(id, 17, 16).x - start.x;
    View view{start, step / 64, 0, 65};
    view.relief.mode = ReliefPresentation::nautical3d;
    view.relief.lightElevation = 20;
    const Point size{width, height};
    for (const bool aboveDatum : {true, false}) {
        const int base = aboveDatum ? 200 : -70;
        const int rise = aboveDatum ? 80 : 20;
        std::vector<std::shared_ptr<const HeightTile>> tiles;
        for (auto parent = id; parent.zoom > 0;) {
            parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
            auto tile = uniformHeightTile(base, TerrainSurface::water);
            tile->id = parent;
            tiles.push_back(tile);
        }
        // Knots 16 and 17 bound the same west-facing slope in both
        // observations. Only the far side of the ridge becomes deeper.
        for (const bool refined : {false, true}) {
            auto bed = uniformHeightTile(base, TerrainSurface::water);
            bed->id = id;
            for (int y = -HeightTile::halo; y <= HeightTile::intervals + HeightTile::halo; ++y) {
                for (int x = -HeightTile::halo; x <= HeightTile::intervals + HeightTile::halo; ++x) {
                    const int delta = refined && x > 17 ? -2 : std::clamp(x - 16, -1, 2);
                    bed->elevations[HeightTile::sampleIndex(x, y)] = base + rise * delta;
                }
            }
            tiles.push_back(bed);
            renderer.setTerrainTiles(tiles);
            tiles.pop_back();
            for (const double pixels : {72., 90.}) {
                view.metersPerPixel = step / pixels;
                view.relief.lightAzimuth = 270;
                const auto west = settledTerrain(renderer, view);
                view.relief.lightAzimuth = 90;
                const auto east = settledTerrain(renderer, view);
                expect(renderer.presentedTerrainTile(id, bed.get()), "Lake bed detail was not resident");
                const ChartCoordinates camera(view, size, size);
                const auto index = [&](double fraction, int elevation) {
                    const auto screen = camera.screenAtRelief({start.x + fraction * step, start.y}, elevation);
                    expect(screen.x >= 0 && screen.x < width && screen.y >= 0 && screen.y < height,
                           "Lake bed sample left the viewport");
                    return (static_cast<std::size_t>(screen.y) * west.width + static_cast<std::size_t>(screen.x)) * 4;
                };
                for (int quarter : {3, 2, 1}) {
                    const auto i = index(quarter * 0.25, base + quarter * rise / 4);
                    expect(west.rgba[i + 2] > west.rgba[i], "Lake bed fixture did not render as water");
                    expect(west.rgba[i + 2] > east.rgba[i + 2] + 3,
                           "Refinement reversed the light on an unchanged underwater slope");
                }
                const auto flat = index(-1.25, base - rise);
                expect(std::abs(west.rgba[flat + 2] - east.rgba[flat + 2]) <= 2,
                       "A neighboring slope cast false directional shading on flat lake water");
            }
        }
    }
}

void testTiltedChartPens(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    auto chart = testChart();
    chart.tiles.clear();
    Tile line;
    line.layer = ChartLayer::contours;
    line.bounds = {-9000, -1, 9000, 1};
    // A 320 m wide catalogue boundary under extreme overzoom.
    for (const auto point : triangles(line.bounds)) {
        line.vertices.push_back({static_cast<float>(point.x), 0, 0, static_cast<float>(point.y),
                                 labelColor, -1, 0, -160});
    }
    chart.tiles.push_back(std::move(line));
    Tile motif;
    motif.layer = ChartLayer::contours;
    motif.order = 2;
    motif.bounds = {-1, -1, 1, 1};
    // A line ornament offset along the path must follow the pen in both
    // shader variants. A normal screen-space glyph would stay upright.
    for (const auto point : std::array<Point, 6>{{{24, 6}, {48, 6}, {24, -6}, {24, -6}, {48, 6}, {48, -6}}}) {
        motif.vertices.push_back({0, 0, static_cast<float>(point.x), static_cast<float>(point.y),
                                  otherSymbolColor, 0.5F, 0.5F, -160});
    }
    motif.vertices.tryGlyphs();
    chart.tiles.push_back(std::move(motif));
    renderer.addChart(chart);
    const std::array<const Chart*, 1> active{&chart};
    renderer.setActiveCharts(active);
    renderer.setTerrainTiles({uniformHeightTile(-100, TerrainSurface::water)});
    for (const double rotation : {0., 90.}) {
        for (const double zoom : {1., 4.}) {
            // Nautical 3D keeps chart linework above the relief.
            View view{{}, zoom, rotation, 76};
            view.relief.mode = ReliefPresentation::nautical3d;
            const auto image = settledTerrain(renderer, view);
            int ink = 0;
            for (int delta = -20; delta <= 20; ++delta) {
                ink += pixel(image, width / 2 + (rotation ? delta : 0),
                             height / 2 + (rotation ? 0 : delta)) == labelColor;
            }
            expect(ink == 2, "A rotated chart boundary expanded or vanished under tilt");
            expect(pixel(image, width / 2 + (rotation ? 3 : 36), height / 2 + (rotation ? 8 : 0)) == otherSymbolColor,
                   "A bounded line motif did not follow its path during overzoom and tilt");
        }
    }
    // Automatic relief shows the seabed in place of lines at sea level.
    const auto seabed = settledTerrain(renderer, {{}, 1, 0, 76});
    expect(!hasColor(seabed, labelColor) && !hasColor(seabed, otherSymbolColor),
           "Automatic relief kept chart linework floating above the seabed");
}

void testReliefAids(SDL_Window* window) {
    using namespace chart;
    constexpr auto lighthouseColor = color(240, 200, 20);
    Renderer renderer(window, {.samples = 1});
    auto fixture = testChart();
    fixture.tiles.clear();
    Tile symbols;
    symbols.order = 10;
    const auto add = [&](Point anchor, std::uint32_t ink, ReliefKind kind, LayoutKind layout,
                         VisibilityClass category) {
        const auto first = static_cast<std::uint32_t>(symbols.vertices.size());
        addMarker(symbols, anchor, ink, kind);
        symbols.markLayout({first + 1, first, 6, 0, layout, false, {.category = category}});
    };
    add({0, 0}, firstBuoyColor, ReliefKind::buoy, LayoutKind::symbol, VisibilityClass::localMark);
    add({200, 0}, lighthouseColor, ReliefKind::lighthouse, LayoutKind::symbol, VisibilityClass::localMark);
    add({-200, 200}, labelColor, ReliefKind::geographicLabel, LayoutKind::name, VisibilityClass::geographic);
    fixture.tiles.push_back(std::move(symbols));
    constexpr auto ringColor = color(255, 40, 220), offshoreColor = color(20, 90, 230);
    auto& major = fixture.tiles.emplace_back();
    major.order = 11;
    addLight(major, {600, 300}, offshoreColor, 51);
    addRing(major, {600, 300}, 60, ringColor, 51);
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    renderer.setTerrainTiles({uniformHeightTile(-100, TerrainSurface::water)});

    View close{{}, 2, 0, 80};
    auto hidden = close;
    hidden.relief.showAids = false;
    const auto moored = settledTerrain(renderer, close);
    const auto bare = settledTerrain(renderer, hidden);
    expect(hasColor(moored, firstBuoyColor) && hasColor(moored, lighthouseColor) && hasColor(moored, labelColor),
           "Relief must show buoys, lighthouses and geographic names together");
    expect(!hasColor(bare, firstBuoyColor) && !hasColor(bare, lighthouseColor) && hasColor(bare, labelColor),
           "Hiding aids over terrain must keep geographic names");
    expect(hasColor(moored, offshoreColor) && hasColor(moored, ringColor) &&
           !hasColor(bare, offshoreColor) && !hasColor(bare, ringColor),
           "The ring of a light must belong to the buoys and lighthouses layer");
    const auto luminance = [](std::uint32_t rgb) {
        return (rgb & 255U) + ((rgb >> 8) & 255U) + ((rgb >> 16) & 255U);
    };
    // The chain hangs below the buoy marker, which reaches nine pixels below its anchor.
    int chain = 0, elsewhere = 0;
    for (int y = height / 2 + 12; y < height / 2 + 40; ++y) {
        for (int x = width / 2 - 4; x <= width / 2 + 4; ++x) {
            chain += luminance(pixel(moored, x, y)) + 60 < luminance(pixel(bare, x, y));
        }
        elsewhere += pixel(moored, width / 2 + 40, y) != pixel(bare, width / 2 + 40, y);
        elsewhere += pixel(moored, width / 2 - 60, y) != pixel(bare, width / 2 - 60, y);
    }
    expect(chain > 40, "A floating buoy over the seabed needs a mooring chain");
    expect(elsewhere == 0, "A mooring chain must stay below its buoy");

    // A lighthouse stands on land and has no chain.
    for (int y = height / 2 + 12; y < height / 2 + 40; ++y) {
        const int x = width / 2 + 100;
        expect(pixel(moored, x, y) == pixel(bare, x, y), "A lighthouse must not be moored");
    }

    // The same depth on Lake Michigan has a positive absolute bed
    // elevation. It must produce the same geometry and chain as at sea.
    auto lake = uniformHeightTile(76, TerrainSurface::water);
    lake->shorePlanes.assign(lake->elevations.size(), 176);
    renderer.setTerrainTiles({lake});
    const auto inland = settledTerrain(renderer, close);
    expect(inland.rgba == moored.rgba, "An elevated lake changed the mooring chain or the bed projection");
    renderer.setTerrainTiles({uniformHeightTile(-100, TerrainSurface::water)});

    // Buoys give way in the overview, but lighthouses remain landmarks.
    View far{{}, 10, 0, 80};
    auto farHidden = far;
    farHidden.relief.showAids = false;
    const auto overview = settledTerrain(renderer, far);
    expect(!hasColor(overview, firstBuoyColor) && hasColor(overview, lighthouseColor),
           "The relief overview must keep lighthouses after buoys are hidden");
    expect(!hasColor(settledTerrain(renderer, farHidden), lighthouseColor),
           "Hiding aids over terrain must also hide lighthouses");

    // Nautical 3D keeps its chart portrayal without chains.
    close.relief.mode = ReliefPresentation::nautical3d;
    hidden.relief.mode = ReliefPresentation::nautical3d;
    const auto nautical = settledTerrain(renderer, close);
    const auto nauticalBare = settledTerrain(renderer, hidden);
    expect(hasColor(nautical, firstBuoyColor), "Nautical 3D must show buoys");
    int nauticalChain = 0;
    for (int y = height / 2 + 12; y < height / 2 + 40; ++y) {
        nauticalChain += luminance(pixel(nautical, width / 2, y)) + 60 < luminance(pixel(nauticalBare, width / 2, y));
    }
    expect(nauticalChain == 0, "Nautical 3D buoys float on the chart surface without chains");
    renderer.removeChart(fixture);
}

void testHarborStepLighting(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const TerrainTileId id{13, 2411, 3084};
    const auto start = terrainTileSample(id, 16, 16);
    const auto step = terrainTileSample(id, 17, 16).x - start.x;
    View view{start, step / 58, 0, 65};
    view.relief.mode = ReliefPresentation::nautical3d;
    std::vector<std::shared_ptr<const HeightTile>> tiles;
    for (auto parent = id; parent.zoom > 0;) {
        parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
        auto tile = uniformHeightTile(-9, TerrainSurface::water);
        tile->id = parent;
        tiles.push_back(tile);
    }
    // The fractional cases have identical integer elevation grids. Zoom
    // in and turn the camera to check the same bank from either side.
    for (double rise : {-1., 1., -8., 8., -.4, .4}) {
        // Both rims of a tall wall have a flat neighbour. The wall still
        // needs directional light while the two horizontal runs stay flat.
        view.relief.depthExaggeration = std::abs(rise) > 1 ? 40 : 12;
        const int base = rise < -1 ? -1 : -9;
        const bool fractional = std::abs(rise) < 1;
        if (fractional) {
            view.rotation = rise > 0 ? 35 : -120;
            view.tilt = rise > 0 ? 72 : 54;
            view.metersPerPixel = step / 78;
        }
        auto bed = uniformHeightTile(base, TerrainSurface::water);
        bed->id = id;
        for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
            for (int x = 17; x <= HeightTile::intervals + 1; ++x) {
                bed->setDisplayElevation(HeightTile::sampleIndex(x, y), base + rise);
            }
        }
        tiles.push_back(bed);
        renderer.setTerrainTiles(tiles);
        tiles.pop_back();
        view.relief.lightAzimuth = 270;
        const auto west = settledTerrain(renderer, view);
        view.relief.lightAzimuth = 90;
        const auto east = settledTerrain(renderer, view);
        expect(renderer.presentedTerrainTile(id, bed.get()), "Harbor bed never reached the display");
        const Point size{width, height};
        const ChartCoordinates camera(view, size, size);
        const auto pixel = [&](double offset, double z) {
            const auto p = camera.screenAtRelief({start.x + offset * step, start.y}, z);
            expect(p.x >= 0 && p.x < width && p.y >= 0 && p.y < height, "Harbor sample outside frame");
            return (static_cast<int>(p.y) * width + static_cast<int>(p.x)) * 4 + 2;
        };
        const auto bank = pixel(.5, base + rise / 2);
        const auto flat = pixel(-1.3, base);
        expect((rise > 0 ? 1 : -1) * (west.rgba[bank] - east.rgba[bank]) > (fractional ? 1 : 5),
               "A harbor slope lost directional shading at whole or fractional metres");
        expect(std::abs(west.rgba[flat] - east.rgba[flat]) <= 2, "A level harbor bed acquired false shading");
    }

    // The chart edge is a quarter cell south of the dry knot. A mask
    // painted on the original sloping triangle passes the top-down test
    // but sinks below the plane as soon as the camera tilts.
    for (double level : {0., 18.25, 176.}) {
        for (double depth : {2., 8.}) {
            auto coast = uniformHeightTile(0, TerrainSurface::land);
            coast->id = id;
            coast->shoreDistances.resize(coast->elevations.size());
            if (level) coast->shorePlanes.assign(coast->elevations.size(), static_cast<float>(level));
            for (int y = -1; y <= HeightTile::intervals + 1; ++y) {
                for (int x = -1; x <= HeightTile::intervals + 1; ++x) {
                    const auto i = HeightTile::sampleIndex(x, y);
                    coast->classification[i] = y <= 16 ? TerrainSurface::land : TerrainSurface::water;
                    coast->setDisplayElevation(i, y <= 16 ? level : level - depth);
                    coast->shoreDistances[i] = y == 16 ? 10 : y == 17 ? 30 : 0;
                }
            }
            tiles.push_back(coast);
            renderer.setTerrainTiles(tiles);
            tiles.pop_back();
            View tilted{start, step / 66, 0, 67};
            tilted.relief.mode = ReliefPresentation::nautical3d;
            tilted.relief.landExaggeration = 12;
            tilted.relief.depthExaggeration = 12;
            const auto image = settledTerrain(renderer, tilted);
            const Point size{width, height};
            const ChartCoordinates camera(tilted, size, size);
            // The chart, buoy anchors and local shoreline all share display zero.
            const auto rim = camera.screenAtRelief({start.x, start.y - step * .25}, 0);
            const auto land = [&](int dy) {
                const auto y = static_cast<int>(rim.y) + dy;
                expect(y >= 0 && y < height, "Waterline outside frame");
                const auto i = (y * width + width / 2) * 4;
                return image.rgba[i] > image.rgba[i + 2];
            };
            expect(land(-2) && !land(2), "A tilted shoreline sank below its local water plane");
        }
    }
}

void testCompressedTerrainNormals(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    View view{{}, 15'000, 0, 65};
    view.relief.mode = ReliefPresentation::nautical3d;
    view.relief.landExaggeration = 50;
    view.relief.lightAzimuth = 90;
    view.relief.lightElevation = 35;

    constexpr std::int16_t summit = 20'000;
    const auto plateau = uniformHeightTile(summit, TerrainSurface::land);
    auto slope = std::make_shared<HeightTile>(*plateau);
    for (int y = -HeightTile::halo; y <= HeightTile::intervals + HeightTile::halo; ++y) {
        for (int x = -HeightTile::halo; x <= HeightTile::intervals + HeightTile::halo; ++x) {
            const auto raw = summit + (x - HeightTile::intervals / 2) * 4'000;
            slope->elevations[HeightTile::sampleIndex(x, y)] = std::clamp(raw, 10'000, 30'000);
        }
    }

    // The visible profile is almost flat because both fields are deep into
    // the height compressor. Raw heights still contain a steep east slope.
    const Point size{width, height};
    const auto sample = ChartCoordinates(view, size, size).screenAtRelief(view.center, summit);
    renderer.setTerrainTiles({plateau});
    const auto flat = settledTerrain(renderer, view);
    renderer.setTerrainTiles({slope});
    const auto compressed = settledTerrain(renderer, view);
    for (int y = 4; y < 12; ++y) {
        const auto i = (static_cast<std::size_t>(sample.y + y) * flat.width +
                        static_cast<std::size_t>(sample.x)) * 4;
        expect(flat.rgba[i] > flat.rgba[i + 2], "The compressed land fixture was not visible");
        for (int channel = 0; channel < 3; ++channel) {
            expect(std::abs(flat.rgba[i + channel] - compressed.rgba[i + channel]) <= 3,
                   "Terrain lighting still sees the raw slope suppressed by nonlinear displacement");
        }
    }
}

void testTerrainDistanceMorph(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto root = std::make_shared<HeightTile>();
    root->elevations.fill(-100);
    root->classification.fill(TerrainSurface::water);
    auto child = std::make_shared<HeightTile>(*root);
    child->id = {1, 1, 0};
    for (int y = 12; y <= 20; ++y) {
        for (int x = 12; x <= 20; ++x) {
            const auto i = child->sampleIndex(x, y);
            child->elevations[i] = 300;
            child->classification[i] = TerrainSurface::land;
        }
    }

    View view{terrainTileBounds(child->id).center(), worldWidth / width / 4, 0, 0};
    view.relief.mode = ReliefPresentation::nautical3d;
    view.relief.shadeStrength = 0;
    // Calibrate against the actual overview camera at this fixed scale.
    const auto heightPerPixel = terrainLodCamera(view).height / view.relief.lodErrorPixels;
    const auto setDistance = [&](double fraction) {
        view.relief.lodErrorPixels = static_cast<float>(terrainLodEnd(child->id.zoom) * fraction / heightPerPixel);
    };
    const auto landPixels = [](const Raster& image) {
        std::size_t total{};
        for (std::size_t i = 0; i < image.rgba.size(); i += 4) total += image.rgba[i] > image.rgba[i + 2];
        return total;
    };
    setDistance(0.70);
    renderer.setTerrainTiles({root});
    const auto parent = snapshot(renderer, view);
    renderer.setTerrainTiles({root, child});
    const auto incoming = snapshot(renderer, view);
    expect(renderer.visibilityReport().terrainTransitionPending &&
           !renderer.presentedTerrainTile(child->id, child.get()) && landPixels(incoming) == landPixels(parent),
           "A newly resident child must start from its actual parent's terrain");

    const auto near = settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(child->id, child.get()), "Finished terrain must report its presented identity");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    const auto detailTriangles = renderer.visibilityReport().submittedTerrainTriangles;

    setDistance(0.90);
    const auto middle = snapshot(renderer, view);
    expect(renderer.visibilityReport().submittedTerrainTriangles == detailTriangles,
           "A partially morphed draw must retain all fine-grid triangles");
    setDistance(1.05);
    const auto far = snapshot(renderer, view);
    expect(!renderer.presentedTerrainTile(child->id, child.get()),
           "A child fully morphed to its parent cannot replace an independent terrain source");
    expect(detailTriangles > 0 && renderer.visibilityReport().submittedTerrainTriangles * 4 == detailTriangles,
           "A fully morphed draw must submit only the nondegenerate parent triangles");
    const auto nearLand = landPixels(near);
    const auto middleLand = landPixels(middle);
    const auto farLand = landPixels(far);
    const auto parentLand = landPixels(parent);
    if (!(nearLand > middleLand && middleLand > farLand && farLand == parentLand)) {
        std::cerr << "CDLOD land pixels: " << nearLand << " near, " << middleLand << " middle, "
                  << farLand << " far, " << parentLand << " parent\n";
    }
    expect(nearLand > middleLand && middleLand > farLand && farLand == parentLand &&
           renderer.geometryActivity().reliefUploads == uploads,
           "The same resident child must continuously morph between detailed and parent surfaces by distance");
}

void testRegionalTerrainBorders(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto root = uniformHeightTile(-900, TerrainSurface::water);
    const auto region = [&](int column, int row, int elevation, std::string source) {
        auto tile = uniformHeightTile(elevation, TerrainSurface::land);
        tile->id = {1, column, row};
        tile->provenance = {.source = std::move(source), .version = "2026", .datum = "Visual MSL"};
        return tile;
    };
    constexpr double spacing = worldWidth / (2 * HeightTile::intervals);
    View view{{}, spacing / 20, 0, 0};
    view.relief.mode = ReliefPresentation::exploration;
    view.relief.shadeStrength = 0;
    const auto allLand = [](const Raster& image) {
        for (int y = -8; y <= 8; ++y) {
            for (int x = -8; x <= 8; ++x) {
                const auto i = (static_cast<std::size_t>(height / 2 + y) * image.width + width / 2 + x) * 4;
                if (image.rgba[i] <= image.rgba[i + 2]) return false;
            }
        }
        return true;
    };
    const auto northwest = region(0, 0, 200, "GEBCO");
    const auto northeast = region(1, 0, 200, "ETOPO");
    const auto southwest = region(0, 1, 200, "GEBCO");
    const auto southeast = region(1, 1, 200, "ETOPO");
    renderer.setTerrainTiles({root, northwest, northeast, southwest, southeast});
    const auto initial = settledTerrain(renderer, view);
    expect(allLand(initial), "Matching elevations across four tiles must preserve land through their corner");
    auto wrapped = view;
    wrapped.center.x = worldWidth / 2;
    expect(allLand(snapshot(renderer, wrapped)), "Matching elevation edges must join across the antimeridian");
    snapshot(renderer, view);

    const auto next = [&](int elevation) {
        renderer.setTerrainTiles({root, region(0, 0, elevation, "ETOPO"), region(1, 0, elevation, "GEBCO"),
                                  region(0, 1, elevation, "ETOPO"), region(1, 1, elevation, "GEBCO")});
    };
    renderer.setTerrainTiles({root, region(0, 0, 1200, "ETOPO"), northeast, southwest, southeast});
    const auto partial = snapshot(renderer, view);
    expect(partial.rgba == initial.rgba && !renderer.visibilityReport().terrainTransitionPending,
           "A replacement with changed shared samples must wait for its neighboring generation");
    next(1200);
    const auto entering = snapshot(renderer, view);
    expect(renderer.visibilityReport().terrainTransitionPending && entering.rgba == initial.rgba,
           "Detailed replacement must start at the previously presented surface");
    SDL_Delay(115);
    const auto afterStall = snapshot(renderer, view);
    expect(renderer.visibilityReport().terrainTransitionPending && allLand(afterStall) && afterStall.rgba != entering.rgba,
           "A delayed draw must present an intermediate replacement without exposing the coarse fallback");
    next(2400);
    for (int i = 0; i < 8; ++i) {
        SDL_Delay(12);
        expect(allLand(snapshot(renderer, view)),
               "Replacement and a queued generation must never expose coarse water at the shared corner");
    }
    const auto settled = settledTerrain(renderer, view);
    expect(allLand(settled) && settled.rgba != initial.rgba,
           "Repeated source replacement must converge to the current elevation generation");
}

void testDiagonalTerrainBalance(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto tile = [](TerrainTileId id, std::int16_t height) {
        auto result = uniformHeightTile(height, TerrainSurface::land);
        result->id = id;
        return result;
    };
    const auto root = tile({}, 10);
    const auto northwest = tile({1, 0, 0}, 300);
    const auto northeast = tile({1, 1, 0}, 300);
    const auto southwest = tile({1, 0, 1}, 300);
    const auto southeast = tile({1, 1, 1}, 300);
    const auto detail = tile({2, 1, 1}, 1000);
    View view{{}, 20'000, 0, 65};
    view.relief.mode = ReliefPresentation::exploration;
    renderer.setTerrainTiles({root, northwest, northeast, southwest, detail});
    settledTerrain(renderer, view);
    expect(!renderer.presentedTerrainTile(detail->id, detail.get()),
           "A diagonal two-level gap must retain the common parent at the visible corner");

    renderer.setTerrainTiles({root, northwest, northeast, southwest, southeast, detail});
    settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(detail->id, detail.get()),
           "Refining the diagonal must release the waiting detailed corner");
}

void testRotatedTerrainClip(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto water = [](TerrainTileId id) {
        auto tile = uniformHeightTile(-400, TerrainSurface::water);
        tile->id = id;
        return tile;
    };
    const auto raised = [&](TerrainTileId id, std::int16_t elevation) {
        auto tile = water(id);
        for (int y = 4; y < HeightTile::intervals - 4; ++y) {
            for (int x = 4; x < HeightTile::intervals - 4; ++x) {
                const auto index = HeightTile::sampleIndex(x, y);
                tile->elevations[index] = elevation;
                tile->classification[index] = TerrainSurface::land;
            }
        }
        return tile;
    };
    const std::vector<std::shared_ptr<const HeightTile>> background{
        water({}), water({1, 0, 0}), water({1, 1, 0}), water({1, 0, 1}), water({1, 1, 1})};
    const auto corner = raised({2, 2, 0}, 1200);

    View view{{}, worldWidth / width / 4, 45, 78};
    view.relief.mode = ReliefPresentation::exploration;
    const auto bounds = terrainTileBounds(corner->id);
    expect(viewportBounds(view, displayedSize(view, {width, height})).intersects(bounds),
           "The rotated test patch must be inside the broad terrain footprint");
    renderer.setTerrainTiles(background);
    const auto before = settledTerrain(renderer, view);

    auto detailed = background;
    detailed.push_back(corner);
    const auto uploads = renderer.geometryActivity().reliefUploads;
    renderer.setTerrainTiles(std::move(detailed));
    const auto clipped = settledTerrain(renderer, view);
    expect(renderer.geometryActivity().reliefUploads == uploads + 1,
           "Clipped terrain must stay available in the resident hierarchy");
    expect(clipped.rgba == before.rgba && !renderer.presentedTerrainTile(corner->id, corner.get()),
           "A patch outside the rotated clip must not contribute to the presented view");

    view.center = bounds.center();
    const auto revealed = settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(corner->id, corner.get()) && revealed.rgba != clipped.rgba &&
           renderer.geometryActivity().reliefUploads == uploads + 1,
           "Panning into the rotated patch must reveal its detail without another upload");

    const TerrainTileId liftedId{1, 1, 1};
    constexpr std::int16_t highLand = 10'000;
    const auto lifted = raised(liftedId, highLand);
    const auto liftedBounds = terrainTileBounds(liftedId);
    view.center = {liftedBounds.center().x, liftedBounds.north + 12'400'000};
    view.rotation = 0;
    view.metersPerPixel = 12'500;
    view.relief.landExaggeration = 12;
    const ChartCoordinates coordinates(view, {width, height}, {width, height});
    expect(coordinates.screenAtProjected({view.center.x, liftedBounds.north}).y > height,
           "The tilted test patch must be outside the viewport before displacement");
    expect(coordinates.screenAtRelief(terrainTileSample(liftedId, HeightTile::intervals / 2, 4), highLand).y < height,
           "The displaced test patch must reach the viewport");
    renderer.setTerrainTiles(background);
    const auto submerged = settledTerrain(renderer, view);
    auto elevatedTerrain = background;
    elevatedTerrain.back() = lifted;
    renderer.setTerrainTiles(std::move(elevatedTerrain));
    const auto elevated = settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(liftedId, lifted.get()),
           "The detailed lifted patch must be admitted");
    expect(elevated.rgba != submerged.rgba,
           "The vertical clip must retain terrain displaced into the tilted viewport");
}

void testTerrainAnchoredOverlays(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    constexpr std::int16_t coarse = 30;
    constexpr std::int16_t native = 230;
    constexpr TerrainTileId westId{12, 2048, 2047};
    constexpr TerrainTileId eastId{12, 2049, 2047};
    const auto tile = [&](TerrainTileId id) {
        auto result = uniformHeightTile(coarse, TerrainSurface::land);
        result->id = id;
        return result;
    };
    std::vector<std::shared_ptr<const HeightTile>> ancestors;
    TerrainTileId parent = westId;
    while (parent.zoom > 0) {
        parent = {parent.zoom - 1, parent.x / 2, parent.y / 2};
        ancestors.push_back(tile(parent));
    }
    const auto region = [&](TerrainTileId id) {
        auto result = tile(id);
        result->provenance = {.source = "GEBCO world / GEBCO regional", .version = "2026", .datum = "Visual MSL"};
        result->elevations.fill(native);
        return result;
    };
    auto initial = ancestors;
    initial.push_back(tile(westId));
    initial.push_back(tile(eastId));
    auto replacement = ancestors;
    replacement.push_back(region(westId));
    replacement.push_back(region(eastId));

    const auto seam = terrainTileSample(westId, HeightTile::intervals, HeightTile::intervals / 2);
    const Point onSeaLevel{seam.x - 180, seam.y};
    const Point atFixedHeight{seam.x + 180, seam.y};
    View view{seam, 3, 0, 65};
    view.relief.mode = ReliefPresentation::exploration;
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    const OverlayStyle style{.stroke = color(220, 20, 100), .fill = color(220, 20, 100), .sizePixels = 16};
    constexpr OverlayId draped = 6101, sea = 6102, fixed = 6103;
    renderer.applyOverlayBatch({{
        {draped, OverlayPoint{toGeographic(seam)}, style, {.depth = OverlayDepth::terrain}},
        {sea, OverlayPoint{toGeographic(onSeaLevel)}, style, {}},
        {fixed, OverlayPoint{toGeographic(atFixedHeight)}, style, {.depth = OverlayDepth::elevation, .elevationMetres = 90}}
    }, {}});
    const auto picked = [&](Point point, OverlayId id) {
        const auto hits = renderer.pickOverlays(point);
        return std::ranges::any_of(hits, [&](const auto& hit) { return hit.id == id; });
    };
    const auto coarsePoint = coordinates.screenAtRelief(seam, coarse);
    const auto nativePoint = coordinates.screenAtRelief(seam, native);
    const auto checkOtherDepths = [&] {
        return picked(coordinates.screenAtProjected(onSeaLevel), sea) &&
            picked(coordinates.screenAtRelief(atFixedHeight, 90), fixed);
    };
    renderer.setTerrainTiles(initial);
    settledTerrain(renderer, view);
    expect(picked(coarsePoint, draped) && !picked(nativePoint, draped) && checkOtherDepths(),
           "An overlay at a shared edge must begin on the coarse surface");

    renderer.setTerrainTiles(replacement);
    snapshot(renderer, view);
    expect(renderer.visibilityReport().terrainTransitionPending && picked(coarsePoint, draped),
           "An overlay at a shared edge must begin replacement on the prior terrain");
    settledTerrain(renderer, view);
    expect(picked(nativePoint, draped) && !picked(coarsePoint, draped) && checkOtherDepths(),
           "A terrain overlay must follow the replacement while other depth modes stay fixed");
    const auto resting = renderer.geometryActivity();
    snapshot(renderer, view);
    expect(renderer.geometryActivity().overlayRebuiltMeshes == resting.overlayRebuiltMeshes,
           "A settled terrain overlay should reuse its projected mesh");

    renderer.setTerrainTiles(initial);
    settledTerrain(renderer, view);
    expect(picked(coarsePoint, draped) && !picked(nativePoint, draped) && checkOtherDepths(),
           "Returning to the coarse source must also return its anchored overlay");
}

void testCoordinatedTerrainAdmission(SDL_Window* window, bool pendingAtStartup) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    expect(renderer.prepareDrawable() && !renderer.prepareDrawable(),
           "An early drawable refresh must leave a reusable swapchain for the first coarse frame");
    constexpr TerrainTileId detailId{3, 3, 3};
    const auto tile = [](TerrainTileId id, std::int16_t elevation) {
        auto result = uniformHeightTile(elevation, TerrainSurface::land);
        result->id = id;
        return result;
    };
    const auto root = tile({}, 30);
    // This camera straddles coarse triangle edges. An interpolated height
    // and normal field must give the same picture on the first fine draw.
    for (int y = -HeightTile::halo; y <= HeightTile::intervals + HeightTile::halo; ++y) {
        for (int x = -HeightTile::halo; x <= HeightTile::intervals + HeightTile::halo; ++x) {
            root->elevations[HeightTile::sampleIndex(x, y)] = static_cast<std::int16_t>(30 + (x * y + x * x) % 70);
        }
    }
    const auto levelOne = tile({1, 0, 0}, 1000);
    const auto levelTwo = tile({2, 1, 1}, 1400);
    const auto detail = tile(detailId, 4200);
    const auto anchor = terrainTileSample(detailId, 16, 16);
    View view{anchor, 1'800, 25, 65};
    view.relief.mode = ReliefPresentation::exploration;
    constexpr OverlayId marker = 6201;
    const OverlayStyle style{.stroke = color(220, 20, 100), .fill = color(220, 20, 100), .sizePixels = 12};
    renderer.applyOverlayBatch({{{marker, OverlayPoint{toGeographic(anchor)}, style, {.depth = OverlayDepth::terrain}}}, {}});
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    const auto oldPoint = coordinates.screenAtRelief(anchor, root->elevations[HeightTile::sampleIndex(14, 14)]);
    const auto nativePoint = coordinates.screenAtRelief(anchor, 4200);
    const auto picked = [&](Point point) {
        return std::ranges::any_of(renderer.pickOverlays(point), [&](const auto& hit) { return hit.id == marker; });
    };
    renderer.setTerrainTiles({root}, pendingAtStartup);
    const auto coarse = snapshot(renderer, view);
    expect(renderer.visibilityReport().terrainAwaitingHierarchy == pendingAtStartup &&
           renderer.presentedTerrainTile({}, root.get()),
           "Coordinated terrain admission must present the coarse root first");

    renderer.setTerrainTiles({root, levelOne, levelTwo, detail});
    const auto entering = snapshot(renderer, view);
    expect(!renderer.visibilityReport().terrainAwaitingHierarchy && renderer.visibilityReport().terrainTransitionPending,
           "A ready hierarchy must start its coordinated transition immediately");
    expect(!renderer.presentedTerrainTile(detailId, detail.get(), true),
           "The target hierarchy must contribute nothing at transition phase zero");
    std::size_t changed{};
    for (std::size_t i = 0; i < coarse.rgba.size(); i += 4) {
        if (std::abs(int(coarse.rgba[i]) - int(entering.rgba[i])) > 2 ||
            std::abs(int(coarse.rgba[i + 1]) - int(entering.rgba[i + 1])) > 2 ||
            std::abs(int(coarse.rgba[i + 2]) - int(entering.rgba[i + 2])) > 2) ++changed;
    }
    expect(changed < static_cast<std::size_t>(width * height / 1000),
           "The nested grid must reproduce the already drawn root at phase zero");
    expect(picked(oldPoint) && !picked(nativePoint),
           "The terrain overlay must begin the prepared transition at its displayed coarse height");

    const auto late = tile({4, 6, 6}, 4200);
    const auto uploadsBeforeLate = renderer.geometryActivity().reliefUploads;
    renderer.setTerrainTiles({root, levelOne, levelTwo, detail, late});
    SDL_Delay(45);
    const auto intermediate = snapshot(renderer, view);
    expect(intermediate.rgba != entering.rgba && renderer.presentedTerrainTile(detailId, detail.get(), true) &&
           !renderer.presentedTerrainTile(detailId, detail.get()),
           "An intermediate draw must contribute detail without counting it as fully admitted");
    const Point blendedPoint{(oldPoint.x + nativePoint.x) / 2, (oldPoint.y + nativePoint.y) / 2};
    expect(picked(blendedPoint), "The terrain overlay must follow the surface during the coordinated blend");
    expect(renderer.geometryActivity().reliefUploads == uploadsBeforeLate + 1 &&
           !renderer.presentedTerrainTile(late->id, late.get(), true),
           "A late descendant must upload without changing the frozen transition target");

    if (!pendingAtStartup) {
        auto distant = view;
        distant.center.x += worldWidth / 3;
        distant.rotation += 20.0;
        snapshot(renderer, distant);
        expect(renderer.presentedTerrainTile({}, root.get()) &&
               !renderer.presentedTerrainTile(detailId, detail.get(), true),
               "Motion away from a frozen late admission must preserve the coarse fallback");
    }

    const auto finished = settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(detailId, detail.get()) && finished.rgba != coarse.rgba,
           "The coordinated cut must admit the prepared deep terrain and reach its final surface");
    expect(picked(nativePoint) && !picked(oldPoint),
           "The terrain overlay must settle at the admitted detail height");
    expect(!renderer.presentedTerrainTile(levelOne->id, levelOne.get()) &&
           !renderer.presentedTerrainTile(levelTwo->id, levelTwo.get()),
           "Intermediate ancestors should remain supporting surfaces in the fully covered viewport");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    const auto repeated = snapshot(renderer, view);
    expect(repeated.rgba == finished.rgba && picked(nativePoint) &&
           renderer.presentedTerrainTile(detailId, detail.get()),
           "A reused settled draw list must preserve the detailed surface and its overlay");
    auto planar = view;
    planar.relief.mode = ReliefPresentation::standard;
    const auto flat = snapshot(renderer, planar);
    expect(flat.rgba != finished.rgba && !renderer.presentedTerrainTile(detailId, detail.get()),
           "Switching to standard presentation must discard the visible terrain draw list");
    expect(snapshot(renderer, view).rgba == finished.rgba && picked(nativePoint) &&
           renderer.geometryActivity().reliefUploads == uploads,
           "Returning to the unchanged camera must reuse the resident textures and restore its overlay");
    renderer.resize();
    expect(renderer.prepareDrawable() && snapshot(renderer, view).rgba == finished.rgba,
           "Refreshing the drawable must preserve resident terrain and its settled overlay");
}

void testLateAdmissionBesideSettledFineTerrain(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto tile = [](TerrainTileId id) {
        auto result = uniformHeightTile(0, TerrainSurface::land);
        result->id = id;
        return result;
    };
    const auto west = tile({2, 1, 2});
    const auto east = tile({2, 2, 2});
    for (const auto& fine : {west, east}) {
        // Both fine tiles have matching edge and halo samples. The old
        // coarse edge cannot represent the peaks at the odd knots.
        for (int y = -HeightTile::halo; y <= HeightTile::intervals + HeightTile::halo; y += 2) {
            for (int x = -HeightTile::halo; x <= HeightTile::intervals + HeightTile::halo; ++x) {
                fine->elevations[HeightTile::sampleIndex(x, y)] = 1000;
            }
        }
    }
    const auto seam = terrainTileSample(east->id, 0, 15);
    View view{seam, 70, 25, 65};
    view.relief.mode = ReliefPresentation::exploration;
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    const auto coarsePoint = coordinates.screenAtRelief(seam, 0);
    const auto finePoint = coordinates.screenAtRelief(seam, 1000);
    expect(std::hypot(finePoint.x - coarsePoint.x, finePoint.y - coarsePoint.y) > 30.0,
           "The mixed-cut fixture must expose a visible displacement at an odd edge knot");
    constexpr OverlayId marker = 6202;
    const OverlayStyle style{.stroke = color(220, 20, 100), .fill = color(220, 20, 100), .sizePixels = 12};
    renderer.applyOverlayBatch({{{marker, OverlayPoint{toGeographic(seam)}, style, {.depth = OverlayDepth::terrain}}}, {}});
    const auto picked = [&](Point point) {
        return std::ranges::any_of(renderer.pickOverlays(point), [&](const auto& hit) { return hit.id == marker; });
    };
    std::vector<std::shared_ptr<const HeightTile>> initial{tile({}), tile({1, 0, 1}), tile({1, 1, 1}), east};
    renderer.setTerrainTiles(initial);
    settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(east->id, east.get()) && picked(coarsePoint) && !picked(finePoint),
           "A settled fine neighbor must remain collapsed to the existing coarse edge");

    initial.push_back(west);
    renderer.setTerrainTiles(initial);
    snapshot(renderer, view);
    expect(!renderer.presentedTerrainTile(west->id, west.get(), true) && picked(coarsePoint) && !picked(finePoint),
           "Late admission must coordinate the shared phase with the settled fine neighbor");
    settledTerrain(renderer, view);
    expect(renderer.presentedTerrainTile(west->id, west.get()) && picked(finePoint) && !picked(coarsePoint),
           "Both edge surfaces must settle on the common fine lattice");
}

void testVisibleTerrainUploadPriority(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    const auto tile = [](TerrainTileId id) {
        auto result = uniformHeightTile(-100, TerrainSurface::water);
        result->id = id;
        return result;
    };
    constexpr TerrainTileId detailId{3, 6, 3};
    View view{terrainTileBounds(detailId).center(), 250, 0, 65};
    view.relief.mode = ReliefPresentation::exploration;
    view.relief.shadeStrength = 0;
    std::vector<std::shared_ptr<const HeightTile>> tiles{
        tile({}), tile({1, 0, 0}), tile({1, 0, 1}), tile({1, 1, 0}), tile({1, 1, 1}), tile({2, 3, 1})};
    renderer.setTerrainTiles(tiles);
    const auto coarse = settledTerrain(renderer, view);

    // Low-numbered guard-band requests would otherwise fill the first
    // eight upload slots before the visible fine tile is reached.
    for (int x = 0; x < 3; ++x) {
        for (int y = 0; y < 4; ++y) tiles.push_back(tile({2, x, y}));
    }
    const auto detail = tile(detailId);
    for (int y = 10; y <= 22; ++y) {
        for (int x = 10; x <= 22; ++x) {
            const auto i = HeightTile::sampleIndex(x, y);
            detail->elevations[i] = 500;
            detail->classification[i] = TerrainSurface::land;
        }
    }
    tiles.push_back(detail);
    renderer.setTerrainTiles(std::move(tiles));
    snapshot(renderer, view);
    expect(renderer.visibilityReport().visibleDraftRelief &&
           !renderer.presentedTerrainTile(detailId, detail.get(), true),
           "A prioritized tile must still start at its parent's surface");
    SDL_Delay(10);
    snapshot(renderer, view);
    expect(renderer.presentedTerrainTile(detailId, detail.get(), true),
           "Visible fine terrain must upload before the offscreen guard band");
    expect(settledTerrain(renderer, view).rgba != coarse.rgba &&
           renderer.presentedTerrainTile(detailId, detail.get()),
           "A prioritized tile must finish admission and provide settled detail");
}

void testSimultaneousRenderers(SDL_Window* window) {
    using namespace chart;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> otherWindow(
        SDL_CreateWindow("Second terrain canvas", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    expect(otherWindow != nullptr, "Could not create the second terrain window");
    const auto resources = std::make_shared<ResourceManager>(ResourceBudgets{.gpuBytes = 64U << 20});
    auto first = std::make_unique<Renderer>(window, RendererOptions{.samples = 1, .resources = resources});
    auto second = std::make_unique<Renderer>(otherWindow.get(), RendererOptions{.samples = 1, .resources = resources});
    const auto firstRoot = uniformHeightTile(1350, TerrainSurface::land);
    const auto secondRoot = uniformHeightTile(-1100, TerrainSurface::water);
    first->setTerrainTiles({firstRoot});
    second->setTerrainTiles({secondRoot});
    const View firstView{.center = mercator(-105, 46), .metersPerPixel = 16'000, .rotation = 18,
        .relief = {.mode = ReliefPresentation::shaded}};
    auto secondView = View{.center = terrainTileSample({1, 1, 0}, 18, 17), .metersPerPixel = 4'000,
        .rotation = -27, .tilt = 66, .relief = {.depthExaggeration = 20, .mode = ReliefPresentation::exploration}};
    const auto firstImage = snapshot(*first, firstView);
    const auto coarse = snapshot(*second, secondView);
    expect(first->presentedTerrainTile({}, firstRoot.get()) && !first->presentedTerrainTile({}, secondRoot.get()) &&
           second->presentedTerrainTile({}, secondRoot.get()) && !second->presentedTerrainTile({}, firstRoot.get()),
           "Renderers sharing a budget selected another renderer's height tile");

    auto detail = uniformHeightTile(-2700, TerrainSurface::water);
    detail->id = {1, 1, 0};
    const auto usage = resources->snapshot();
    const auto optionalBudget = usage.budget.gpuBytes - usage.budget.gpuBytes / 4;
    expect(optionalBudget > usage.gpuBytes + 1024,
           "Two coarse terrain renderers exceeded the test budget");
    auto pressure = resources->tryReserve(ResourceKind::gpuOther, optionalBudget - usage.gpuBytes - 1024);
    expect(pressure.has_value(), "Could not reserve shared GPU memory for the pressure test");
    second->setTerrainTiles({secondRoot, detail});
    expect(snapshot(*second, secondView).rgba == coarse.rgba &&
           second->visibilityReport().resourceLimitedRelief > 0,
           "GPU pressure must keep the second canvas's coarse terrain visible");
    expect(snapshot(*first, firstView).rgba == firstImage.rgba,
           "The second canvas's upload retry changed the first canvas's terrain");

    first.reset();
    expect(second->reliefUploadMayRetry(),
           "Releasing one canvas's GPU allocations did not unblock terrain admission in the other");
    const auto refined = settledTerrain(*second, secondView);
    expect(refined.rgba != coarse.rgba && second->presentedTerrainTile(detail->id, detail.get()),
           "The surviving canvas did not refine after shared GPU pressure subsided");
    pressure.reset();
    auto planar = secondView;
    planar.relief.mode = ReliefPresentation::standard;
    expect(snapshot(*second, planar).rgba != refined.rgba && second->visibilityReport().visibleDraftRelief == 0,
           "Leaving relief after pressure must clear the presented terrain");
    expect(snapshot(*second, secondView).rgba == refined.rgba,
           "Re-entering relief must restore the same terrain after pressure");

    SDL_SetWindowSize(otherWindow.get(), width + 64, height + 40);
    second->resize();
    secondView.rotation += 16;
    secondView.tilt -= 4;
    const auto resized = settledTerrain(*second, secondView);
    expect(resized.width == width + 64 && resized.height == height + 40 &&
           second->visibilityReport().visibleDraftRelief > 0,
           "The surviving canvas lost coverage while enlarging its drawable");
    second.reset();
    expect(resources->snapshot().gpuBytes == 0, "Canvas destruction leaked a managed Vulkan allocation");
}

void testExactNauticalCoverageOnTerrain(SDL_Window* window) {
    using namespace chart;
    Renderer renderer(window, {.samples = 1});
    View view{{}, 1, 0, 70};
    view.relief.mode = ReliefPresentation::nautical3d;
    constexpr auto coverageInk = color(68, 136, 67);
    constexpr auto chartInk = color(126, 59, 142);

    Chart fixture;
    fixture.bounds = {-230, -220, 230, 220};
    auto& coverage = fixture.tiles.emplace_back();
    coverage.bounds = fixture.bounds;
    coverage.layer = ChartLayer::coverage;
    const auto addQuad = [](Tile& tile, Bounds bounds, std::uint32_t ink) {
        for (const auto point : triangles(bounds)) {
            tile.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, ink});
        }
    };
    // The coverage triangles surround an interior no-data hole.
    for (const auto quad : {Bounds{-230, -220, -75, 220}, Bounds{75, -220, 230, 220},
                            Bounds{-75, -220, 75, -65}, Bounds{-75, 65, 75, 220}}) {
        addQuad(coverage, quad, coverageInk);
    }
    auto& area = fixture.tiles.emplace_back();
    area.bounds = {-210, -55, -105, 55};
    area.layer = ChartLayer::areas;
    area.order = 1;
    addQuad(area, area.bounds, chartInk);
    area.reliefRanges.push_back({ReliefKind::area, 0, 6});

    const auto terrain = uniformHeightTile(30, TerrainSurface::land);
    renderer.setTerrainTiles({terrain});
    const auto uncovered = snapshot(renderer, view);
    expect(renderer.presentedTerrainTile(terrain->id, terrain.get()), "The fixture did not present its heightfield");
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    renderer.setChartDisplay({.layers = allChartLayers & ~layerBit(ChartLayer::coverage)});

    const auto at = [&](const Raster& image, Point projected) {
        const Point size{width, height};
        const auto screen = ChartCoordinates(view, size, size).screenAtProjected(projected);
        return pixel(image, static_cast<int>(screen.x), static_cast<int>(screen.y));
    };
    auto standard = view;
    standard.relief.mode = ReliefPresentation::standard;
    const auto flat = snapshot(renderer, standard);
    expect(at(flat, {-150, 0}) == chartInk && at(flat, {150, 0}) != coverageInk,
           "Hiding the coverage layer must keep the standard chart area fill");

    const auto nautical = snapshot(renderer, view);
    expect(at(nautical, {-150, 0}) == chartInk && at(nautical, {150, 0}) == coverageInk &&
               at(nautical, {0, 135}) == coverageInk,
           "Exact ENC color and coverage must take precedence over heightfields in nautical relief");
    expect(at(nautical, {0, 0}) == at(uncovered, {0, 0}) &&
               at(nautical, {280, 0}) == at(uncovered, {280, 0}),
           "The ENC no-data hole and the area outside coverage must keep their terrain fallback");

    auto tilted = view;
    tilted.relief.mode = ReliefPresentation::automatic;
    const auto automatic = snapshot(renderer, tilted);
    expect(at(automatic, {-150, 0}) == at(uncovered, {-150, 0}) &&
               at(automatic, {150, 0}) == at(uncovered, {150, 0}),
           "Automatic tilt must reveal terrain inside the loaded ENC with overlays on");
    tilted.relief.opacity = 0;
    expect(at(snapshot(renderer, tilted), {-150, 0}) == chartInk,
           "The chart must supply the fill when the terrain is invisible");

    auto exploration = view;
    exploration.relief.mode = ReliefPresentation::exploration;
    const auto annotated = snapshot(renderer, exploration);
    renderer.setChartDisplay({.layers = layerBit(ChartLayer::relief)});
    const auto terrainOnly = snapshot(renderer, exploration);
    expect(snapshot(renderer, view).rgba == terrainOnly.rgba,
           "Disabling the nautical layer must also disable the opaque 3D coverage mask");
    renderer.setActiveCharts({});
    expect(annotated.rgba == terrainOnly.rgba,
           "Nautical annotations must not bring back opaque chart fills in exploration");
    expect(terrainOnly.rgba == snapshot(renderer, exploration).rgba &&
               at(terrainOnly, {-150, 0}) != chartInk,
           "Exploration with nautical content hidden must reveal terrain under ENC coverage");
    renderer.removeChart(fixture);

    // The decoded page stops halfway through a coverage triangle. A
    // discarded fragment must not reserve chart depth in the unloaded half.
    fixture.meshPage = ChartMeshPage{{-230, -220, 0, 220}, true};
    renderer.setChartDisplay({});
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    const auto partial = snapshot(renderer, view);
    expect(at(partial, {-150, 0}) == chartInk && at(partial, {150, 0}) == at(uncovered, {150, 0}),
           "Partial ENC coverage must leave the terrain visible outside the decoded page");
    renderer.removeChart(fixture);
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2) testBostonMetadata(argv[1]);
        if (argc > 2) throw std::runtime_error("Usage: relief-render-tests [BOSTON_CACHE]");
        const Video video;
        const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
            SDL_CreateWindow("Relief rendering test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                             width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
        if (!window) throw std::runtime_error(SDL_GetError());
        testInlandPalette(window.get());
        testLakeBedLighting(window.get());
        testHarborStepLighting(window.get());
        testTiltedChartPens(window.get());
        testReliefAids(window.get());
        testGpuHeightTiles(window.get());
        testCompressedTerrainNormals(window.get());
        testTerrainDistanceMorph(window.get());
        testRegionalTerrainBorders(window.get());
        testDiagonalTerrainBalance(window.get());
        testRotatedTerrainClip(window.get());
        testTerrainAnchoredOverlays(window.get());
        testCoordinatedTerrainAdmission(window.get(), true);
        testCoordinatedTerrainAdmission(window.get(), false);
        testLateAdmissionBesideSettledFineTerrain(window.get());
        testVisibleTerrainUploadPriority(window.get());
        testExactNauticalCoverageOnTerrain(window.get());
        testSimultaneousRenderers(window.get());
        testDepthAttachmentUnderGpuPressure(window.get());
        testMultisamplingPreservesChartHeadroom(window.get());
        testTerrainReplacementAllocationFailure(window.get());
        testTerrainRetryAfterChartRetirement(window.get(), false);
        testTerrainRetryAfterChartRetirement(window.get(), true);
        testChartAdmissionAfterTerrainRetirement(window.get());
        testChartAdmissionAfterSharedGpuRelease(window.get());
        testGpuMemoryReuse(window.get());
        testChartAdmissionOverGraticule(window.get(), false);
        testChartAdmissionOverGraticule(window.get(), true);
        const auto fixture = testChart();
        const auto resources = std::make_shared<chart::ResourceManager>();
        chart::Renderer renderer(window.get(), {.samples = 1, .resources = resources});
        testReliefTiltContinuity(renderer);
        testDecluttering(renderer, fixture);
        testPaletteSwitch(renderer);
        testFixedColorsAtNight(renderer);
        testCommunityWaterPattern(renderer);
        testWorldOverview(renderer);
        testNightShadow(renderer);
        testPresentedPicking(renderer, window.get());
        testAnnotationPriorityAtCapacity(renderer);
        testChartRasterPages(renderer);
        testChartRasterTiles(renderer);
        testDriverRasterAllocationFailure(renderer);
        testPartialChartPage(renderer);
        testRasterPanHandoff(renderer);
        testChartRasterReplacementUnderPressure(renderer, *resources);
        testDynamicOverlays(renderer, fixture, *resources);
        testMultipartHighlightAtDateline(renderer);
        testCriticalRasterAdmission(renderer, *resources);
        testScreenOverlayAntialiasing(renderer);
        testGeographicStrokeAntialiasing(renderer);
        testRoundedBoxAntialiasing(renderer);
        testUiIsolation(renderer, *resources);
        testOverlayReplacementUnderPressure(renderer, *resources);
        testPresentedOverlayAvailability(renderer, *resources);
        testVectorAdmissionAfterRasterPan(renderer, *resources);
        testBasemapComposition(renderer);
        testBasemapGpuPressure();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
