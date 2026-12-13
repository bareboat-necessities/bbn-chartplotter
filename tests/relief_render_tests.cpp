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
#include "relief/relief_mesh.hpp"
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
#include <memory>
#include <new>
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
    return __real_vkAllocateMemory(device, info, allocator, memory);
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
constexpr auto reliefAreaColor = chart::color(52, 64, 76);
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
    addMarker(symbols, {0, 300}, labelColor, chart::ReliefKind::geographicLabel);
    addMarker(symbols, {250, -130}, soundingColor);
    addMarker(symbols, {-130, 155}, otherSymbolColor);
    addMarker(symbols, {-280, 0}, firstBuoyColor, chart::ReliefKind::buoy);
    addMarker(symbols, {-245, 0}, secondBuoyColor, chart::ReliefKind::buoy);
    addMarker(symbols, {130, 0}, separateBuoyColor, chart::ReliefKind::buoy);
    fixture.tiles.push_back(std::move(symbols));
    return fixture;
}

std::shared_ptr<chart::ReliefMesh> surface(chart::Bounds bounds, float elevation,
                                          chart::ReliefMaterial material = chart::ReliefMaterial::inferred) {
    auto mesh = std::make_shared<chart::ReliefMesh>();
    mesh->bounds = bounds;
    mesh->minimumElevation = mesh->maximumElevation = elevation;
    for (const auto point : triangles(bounds)) {
        mesh->indices.push_back(static_cast<std::uint32_t>(mesh->vertices.size()));
        mesh->vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y),
                                  elevation, 0, 0, 1, material, elevation});
    }
    return mesh;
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

void testDraftReliefComposition(chart::Renderer& renderer) {
    using namespace chart;
    constexpr View steep{{0, 0}, 1, 0, 70};
    constexpr Point center{width / 2, height / 2};
    constexpr int outsideDetail = width / 2 + 160;
    const auto coarse = surface({-1100, -1100, 1100, 1100}, 8, ReliefMaterial::land);
    const auto detail = surface({-110, -900, 110, 900}, 0, ReliefMaterial::water);
    renderer.setActiveCharts({});
    renderer.setRelief({detail});
    const auto detailOnly = snapshot(renderer, steep);
    renderer.setRelief({});
    renderer.setReliefDraft({coarse});
    const auto draft = snapshot(renderer, steep);
    expect(renderer.visibilityReport().visibleDraftRelief == 1 && !renderer.pick(center).terrain,
           "Draft terrain must shade the viewport without a pickable elevation");
    expect(pixel(draft, width / 2, height / 2) != pixel(detailOnly, width / 2, height / 2),
           "Draft and detailed test surfaces must use distinct colors");

    renderer.setRelief({detail});
    const auto refined = snapshot(renderer, steep);
    expect(pixel(refined, width / 2, height / 2) == pixel(detailOnly, width / 2, height / 2),
           "A higher draft surface must not occlude refined detail");
    expect(pixel(refined, outsideDetail, height / 2) == pixel(draft, outsideDetail, height / 2),
           "Draft relief must remain visible outside the refined region");
    expect(renderer.pick(center).terrain.has_value(), "Refined terrain must remain pickable");

    const auto chart = testChart();
    renderer.addChart(chart);
    const std::array active{&chart};
    renderer.setActiveCharts(active);
    const auto incompatible = std::make_shared<ReliefMesh>(*detail);
    incompatible->bounds.east = 250;
    incompatible->provenance.push_back({"test datum", "MLLW", DatumStatus::unavailable, 0, 1});
    renderer.setRelief({incompatible});
    const auto protectedArea = snapshot(renderer, steep);
    renderer.setReliefDraft({});
    const auto flatChartFill = snapshot(renderer, steep);
    expect(pixel(protectedArea, outsideDetail, height / 2) == pixel(flatChartFill, outsideDetail, height / 2),
           "Chart fill with unavailable datum conversion must remain visible above draft relief");
    renderer.removeChart(chart);
    renderer.setRelief({});
}

void testEmptyDatumFillProtection(chart::Renderer& renderer) {
    using namespace chart;
    constexpr View steep{{}, 1, 0, 70};
    constexpr int row = height / 2;
    constexpr int west = width / 2 - 100, east = width / 2 + 100;
    auto fixture = testChart();
    fixture.tiles.clear();
    auto& area = fixture.tiles.emplace_back();
    area.bounds = {-300, -500, 300, 500};
    for (const auto point : triangles(area.bounds)) {
        area.vertices.push_back({static_cast<float>(point.x), static_cast<float>(point.y), 0, 0, areaColor});
    }
    area.reliefRanges.push_back({ReliefKind::area, 0, 6});
    renderer.addChart(fixture);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&fixture});
    renderer.setRelief({});
    renderer.setReliefDraft({});
    const auto chartFill = snapshot(renderer, steep);

    const auto coarse = surface({-1100, -1100, 1100, 1100}, 8, ReliefMaterial::land);
    renderer.setReliefDraft({coarse});
    const auto draft = snapshot(renderer, steep);
    expect(pixel(draft, west, row) != pixel(chartFill, west, row) &&
               pixel(draft, east, row) != pixel(chartFill, east, row),
           "The fixture should show draft over both uncovered ENC fills");

    renderer.setReliefFillProtection({{-300, -500, 0, 500}});
    const auto masked = snapshot(renderer, steep);
    expect(pixel(masked, west, row) == pixel(chartFill, west, row) &&
               pixel(masked, east, row) == pixel(draft, east, row) &&
               renderer.visibilityReport().visibleDetailedRelief == 0,
           "A chart polygon crossing a protected tile edge must leave the neighboring draft visible");
    constexpr View rotated{{}, 1, 30, 70};
    const auto rotatedMask = snapshot(renderer, rotated);
    renderer.setReliefFillProtection({{-300, -500, -40, 500}, {-200, -500, 0, 500}});
    const auto rotatedUnion = snapshot(renderer, rotated);
    expect(rotatedUnion.rgba == rotatedMask.rgba,
           "Projected protection must respect the union of intersecting masks when the chart rotates");

    renderer.setReliefFillProtection({{100, -500, 100.000001, 500}});
    const auto collapsed = snapshot(renderer, steep);
    expect(collapsed.rgba == draft.rgba, "A protection rectangle that rounds to zero must not protect an entire fill");

    const auto partial = surface({180, 100, 250, 500}, 0, ReliefMaterial::water);
    partial->bounds.south = -500;
    partial->provenance.push_back({"test datum", "MLLW", DatumStatus::partial, 1, 1});
    renderer.setRelief({partial});
    renderer.setReliefFillProtection({{-300, -500, 0, 500}});
    const auto mixed = snapshot(renderer, steep);
    constexpr int omitted = width / 2 + 215;
    expect(pixel(mixed, west, row) == pixel(chartFill, west, row) &&
               pixel(mixed, east, row) == pixel(draft, east, row) &&
               pixel(mixed, omitted, row) == pixel(chartFill, omitted, row),
           "Fully and partially omitted tiles must protect their fills without covering the draft between them");
    renderer.setRelief({});
    renderer.setReliefFillProtection({});
    renderer.setReliefDraft({});
    renderer.removeChart(fixture);
}

void testReliefEdgeFeather(chart::Renderer& renderer) {
    using namespace chart;
    constexpr View steep{{}, 1, 0, 70};
    constexpr int row = height / 2;
    constexpr int leftEdge = width / 2 - 110;
    constexpr int rightEdge = width / 2 + 110;
    const auto coarse = surface({-1100, -1100, 1100, 1100}, 0, ReliefMaterial::land);
    const auto detail = surface({-110, -900, 110, 900}, 0, ReliefMaterial::water);
    detail->frame = "EGM2008";
    detail->physical.assign(detail->vertices.size(), -14);
    const auto adjacent = surface({110, -900, 420, 900}, -10, ReliefMaterial::water);
    adjacent->frame = detail->frame;
    const auto colorDifference = [](std::uint32_t a, std::uint32_t b) {
        int difference{};
        for (unsigned shift : {0U, 8U, 16U}) {
            difference += std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
        }
        return difference;
    };
    renderer.setActiveCharts({});
    renderer.setReliefDraft({coarse});
    const auto draft = snapshot(renderer, steep);
    renderer.setRelief({detail});
    const auto feathered = snapshot(renderer, steep);
    const auto draftColor = pixel(draft, leftEdge, row);
    const auto detailColor = pixel(feathered, width / 2, row);
    const auto hardStep = colorDifference(draftColor, detailColor);
    int blendedStep{};
    for (int x = leftEdge - 1; x < leftEdge + 14; ++x) {
        blendedStep = std::max(blendedStep, colorDifference(pixel(feathered, x, row), pixel(feathered, x + 1, row)));
    }
    expect(hardStep > 32 && blendedStep * 4 < hardStep &&
               pixel(feathered, leftEdge - 1, row) == draftColor &&
               pixel(feathered, leftEdge + 18, row) == detailColor,
           "The draft edge should feather over a narrow band without obscuring the detail interior");
    const auto terrain = renderer.pick({leftEdge + 5, row}).terrain;
    expect(terrain && terrain->physicalElevationMetres && std::abs(*terrain->physicalElevationMetres + 14) < 1e-9,
           "Visual feathering must retain the detailed mesh's physical elevation");

    renderer.setRelief({detail, adjacent});
    const auto continued = snapshot(renderer, steep);
    expect(pixel(continued, rightEdge - 1, row) == detailColor &&
               pixel(continued, rightEdge, row) == pixel(continued, rightEdge + 20, row),
           "A continuation in the same datum must not expose draft between detailed tiles");

    const auto partial = surface({110, -900, 420, -300}, -10, ReliefMaterial::water);
    partial->bounds = adjacent->bounds;
    partial->frame = adjacent->frame;
    renderer.setRelief({detail, partial});
    const auto missingEdge = snapshot(renderer, steep);
    expect(pixel(missingEdge, rightEdge - 3, row) == pixel(feathered, rightEdge - 3, row),
           "A partial neighbor bounding box must not suppress the feather across its uncovered edge");
    constexpr int coveredRow = row + 140;
    expect(pixel(missingEdge, rightEdge - 3, coveredRow) == pixel(continued, rightEdge - 3, coveredRow) &&
               pixel(continued, rightEdge - 3, coveredRow) != pixel(feathered, rightEdge - 3, coveredRow),
           "The indexed part of a partial shared edge must remain opaque");

    const auto lower = surface({110, -900, 420, 0}, -10, ReliefMaterial::water);
    const auto upper = surface({110, 0, 420, 900}, -10, ReliefMaterial::water);
    lower->frame = upper->frame = detail->frame;
    renderer.setRelief({detail, lower, upper});
    const auto subdivided = snapshot(renderer, steep);
    expect(pixel(subdivided, rightEdge - 3, row) == pixel(continued, rightEdge - 3, row),
           "Two indexed neighbor edges together must suppress the feather along a shared side");

    const auto separate = std::make_shared<ReliefMesh>(*adjacent);
    separate->frame = "NAVD88";
    renderer.setRelief({detail, separate});
    const auto mixed = snapshot(renderer, steep);
    expect(colorDifference(pixel(mixed, rightEdge - 1, row), draftColor) < 5 &&
               colorDifference(pixel(mixed, rightEdge, row), draftColor) < 5 &&
               pixel(mixed, rightEdge + 20, row) == pixel(continued, rightEdge + 20, row),
           "Edges in different datums should shade into the draft without moving the detailed surfaces");

    const auto chart = testChart();
    renderer.addChart(chart);
    renderer.setActiveCharts(std::array<const Chart*, 1>{&chart});
    const auto charted = snapshot(renderer, steep);
    expect(pixel(charted, leftEdge + 4, row) == detailColor,
           "The displayed draft should leave charted relief edges opaque");
    renderer.removeChart(chart);
    renderer.setRelief({});
    renderer.setReliefDraft({});
}

void testReliefFeatherOcclusion(chart::Renderer& renderer) {
    using namespace chart;
    constexpr View steep{{}, 1, 0, 70};
    const ChartCoordinates coordinates(steep, {width, height}, {width, height});
    const auto draft = surface({-1100, -1100, 1100, 1100}, 0, ReliefMaterial::land);
    const auto near = surface({-450, -550, 450, 0}, 50, ReliefMaterial::water);
    near->frame = "NAVD88";
    const auto far = surface({-450, 0, 450, 1000}, -10, ReliefMaterial::water);
    far->frame = "EGM2008";
    const auto sampleRow = static_cast<int>(std::round(coordinates.screenAtRelief({0, 0}, 50).y + 5));
    renderer.setActiveCharts({});
    renderer.setReliefDraft({draft});
    renderer.setRelief({near});
    const auto draftBehindEdge = snapshot(renderer, steep);
    renderer.setRelief({far});
    const auto farCore = snapshot(renderer, steep);
    renderer.setRelief({near, far});
    const auto nearFirst = snapshot(renderer, steep);
    renderer.setRelief({far, near});
    const auto farFirst = snapshot(renderer, steep);
    const auto blended = pixel(nearFirst, width / 2, sampleRow);
    expect(nearFirst.rgba == farFirst.rgba && blended != pixel(draftBehindEdge, width / 2, sampleRow) &&
               blended != pixel(farCore, width / 2, sampleRow),
           "An overlapping translucent edge must blend over the opaque detail core in either submission order");
    renderer.setRelief({});
    renderer.setReliefDraft({});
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
    renderer.setRelief({});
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
    renderer.setRelief({surface({-45, -140, 45, 140}, 0, ReliefMaterial::land)});
    const auto relief = snapshot(renderer, {{}, 1, 0, 70});
    expect(at(relief, 100) == water && at(relief, 0) != water && renderer.basemapViewReady(),
           "Basemap must shade relief gaps without painting over admitted terrain");
    renderer.setRelief({});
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

void testDraftYieldsToEncUnderGpuPressure() {
    using namespace chart;
    constexpr std::size_t mib = 1U << 20;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Draft GPU pressure test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    ResourceBudgets budgets;
    budgets.gpuBytes = 96 * mib;
    const auto resources = std::make_shared<ResourceManager>(budgets);
    Renderer renderer(window.get(), {.samples = 1, .resources = resources});
    constexpr View view{{}, 1, 0, 70};
    const auto paint = [&](const Raster& image) { return pixel(image, width / 2, height / 2); };

    auto official = testChart();
    official.tiles.resize(1);
    official.tiles.front().vertices.resize(600'000);
    const auto addChart = [&] {
        renderer.addChart(official);
        renderer.setActiveCharts(std::array<const Chart*, 1>{&official});
    };
    const auto baselineColor = paint(snapshot(renderer, view));
    snapshot(renderer, view);
    const auto idle = resources->snapshot();
    addChart();
    const auto chartColor = paint(snapshot(renderer, view));
    renderer.removeChart(official);
    snapshot(renderer, view);
    snapshot(renderer, view);
    // Retiring the first page and uploading again takes the other frame slot.
    // A discrete GPU can keep its transfer staging in both slots after this.
    addChart();
    expect(paint(snapshot(renderer, view)) == chartColor, "The second frame slot did not upload the ENC fixture");
    const auto chartResident = resources->snapshot();
    expect(chartColor != baselineColor && chartResident.gpuBytes > idle.gpuBytes + 16 * mib,
           "The pressure fixture must allocate a separately visible ENC page");
    renderer.removeChart(official);
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto draft = surface({-1100, -1100, 1100, 1100}, 0, ReliefMaterial::land);
    draft->vertices.resize(100'000);

    const auto compete = [&](bool deferDraftFence) {
        const auto pressure = resources->tryReserve(ResourceKind::gpuOther,
            budgets.gpuBytes - chartResident.gpuBytes, Priority::criticalOverlay);
        expect(pressure.has_value(), "The fixture could not leave enough memory for exactly one ENC");
        addChart();
        if (deferDraftFence) {
            {
                const HoldQueriedFences hold;
                snapshot(renderer, view);
                const auto report = renderer.visibilityReport();
                expect(report.resourceLimitedTiles == 1 && report.visibleDraftRelief == 0 &&
                           renderer.chartGeometryUploadPending() && !renderer.chartGeometryUploadMayRetry(),
                       "A draft that blocked visible ENC must wait for its preceding fence without resubmitting");
            }
            expect(renderer.chartGeometryUploadMayRetry(),
                   "The completed draft fence must wake the idle ENC retry");
        }
        const auto result = snapshot(renderer, view);
        const auto report = renderer.visibilityReport();
        expect(paint(result) == chartColor && report.resourceLimitedTiles == 0 && report.visibleDraftRelief == 0,
               "Optional draft geometry must not block the visible ENC on the same frame");
        renderer.removeChart(official);
    };
    renderer.setReliefDraft({draft});
    compete(false);
    snapshot(renderer, view);
    snapshot(renderer, view);
    expect(renderer.visibilityReport().visibleDraftRelief == 1,
           "The draft must become resident once chart pressure is relaxed");
    compete(true);

    constexpr View flat{{}, 1};
    renderer.setReliefDraft({});
    snapshot(renderer, flat);
    snapshot(renderer, flat);
    const auto addRaster = [&](const std::shared_ptr<Chart>& chart) {
        renderer.addChart(chart);
        renderer.setActiveCharts(std::array<const Chart*, 1>{chart.get()});
    };
    auto raster = std::make_shared<Chart>();
    raster->inventoryId = "fixture:pending-draft-raster";
    raster->bounds = {-250, -170, 250, 170};
    auto page = std::make_shared<ChartRasterPage>();
    constexpr auto rasterSide = 1024;
    page->raster = {raster->bounds, rasterSide, rasterSide, std::vector<std::uint8_t>(rasterSide * rasterSide * 4, 255)};
    page->metresPerPixel = 1;
    raster->rasterPage = std::move(page);
    addRaster(raster);
    expect(paint(snapshot(renderer, flat)) == color(255, 255, 255),
           "The raster pressure fixture did not render its chart page");
    const auto rasterResident = resources->snapshot();
    renderer.removeChart(*raster);
    snapshot(renderer, flat);
    snapshot(renderer, flat);
    renderer.setReliefDraft({draft});
    snapshot(renderer, view);
    expect(renderer.visibilityReport().visibleDraftRelief == 1, "The raster pressure fixture has no resident draft");
    const auto rasterPressure = resources->tryReserve(ResourceKind::gpuOther,
        budgets.gpuBytes - rasterResident.gpuBytes, Priority::criticalOverlay);
    expect(rasterPressure.has_value(), "The fixture could not leave enough memory for exactly one raster page");
    {
        const HoldQueriedFences hold;
        renderer.setReliefDraft({});
        addRaster(raster);
        snapshot(renderer, flat);
        expect(renderer.visibilityReport().resourceLimitedRasterPages == 1 && !renderer.chartRasterUploadMayRetry(),
               "The raster should wait when the retired draft's fence has not been observed");
    }
    expect(renderer.chartRasterUploadMayRetry(), "The completed draft fence must wake the idle raster retry");
    expect(paint(snapshot(renderer, flat)) == color(255, 255, 255) &&
               renderer.visibilityReport().resourceLimitedRasterPages == 0,
           "The idle raster retry must display the chart after reclaiming the finished draft");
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
    const OverlayPolicy ui{.pickable = false, .zOrder = 200};
    renderer.applyOverlayBatch({{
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
    expect(colors({39, 70, 300, 100}) > 16,
           "Screen text lost its full grayscale coverage in the Vulkan pass");
    expect(renderer.pickOverlays({320, 200}, 20).empty(), "UI masks became pickable chart objects");
    snapshot(renderer, view); // Warm the other frame's persistent vertex buffer.
    const auto warm = renderer.geometryActivity();
    const auto moved = snapshot(renderer, {{9000, 16000}, 10, 37, 76});
    expect(moved.rgba == image.rgba, "Camera orientation changed the fixed UI mask or its sampling");
    const auto stable = renderer.geometryActivity();
    expect(stable.overlayRebuiltMeshes == warm.overlayRebuiltMeshes &&
           stable.overlayVertexUploadBytes == warm.overlayVertexUploadBytes &&
           stable.overlayImageUploadBytes == warm.overlayImageUploadBytes,
           "A camera move rerasterized or uploaded the fixed UI masks");
    renderer.applyOverlayBatch({{}, {801, 802}});
    expect(snapshot(renderer, view).rgba == before.rgba, "Removing UI masks did not restore the chart");
}

void testReliefTiltContinuity(chart::Renderer& renderer) {
    const chart::Point viewport{width, height};
    const chart::Point probe{width * 0.5, height * 0.5};
    chart::Navigation navigation;
    navigation.restore({{0, 0}, 2, 0, 61}, viewport);
    renderer.setRelief({surface({-2000, -2000, 2000, 2000}, 0)});
    snapshot(renderer, navigation.view());
    expect(renderer.pick(probe).terrain.has_value(), "The tilt fixture did not present relief");
    const auto uploads = renderer.geometryActivity().reliefUploads;

    for (double tilt : {59.0, 60.0, 61.0, 59.0}) {
        navigation.orient(7, tilt - navigation.view().tilt, probe);
        snapshot(renderer, navigation.view());
        expect(renderer.pick(probe).terrain.has_value(), "A small tilt reversal dropped presented relief");
        expect(renderer.geometryActivity().reliefUploads == uploads,
               "A small tilt reversal uploaded unchanged relief geometry");
    }
    navigation.orient(0, -1, probe);
    snapshot(renderer, navigation.view());
    expect(!renderer.pick(probe).terrain.has_value(), "Relief stayed visible at the exit tilt");
    navigation.orient(0, 2, probe);
    snapshot(renderer, navigation.view());
    expect(!renderer.pick(probe).terrain.has_value(), "Relief reappeared before the entry tilt");
    renderer.setRelief({});
}

void testDecluttering(chart::Renderer& renderer, const chart::Chart& chart) {
    renderer.addChart(chart);
    const std::array active{&chart};
    renderer.setActiveCharts(active);
    // Partial DEM coverage puts a symbol in the uncovered area and an isolated
    // buoy on the shaded surface, so either half of the compositing path is tested.
    renderer.setRelief({surface({-155, -2400, 155, 2400}, 10)});
    const auto flat = snapshot(renderer, {{0, 0}, 2, 0, 60});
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
        expect(hasColor(close, reliefAreaColor) && !hasColor(close, areaColor),
               "A muted chart area should fill gaps in the relief");
        expect(hasColor(close, labelColor), "A geographical label should remain visible at close range");
        expect(!hasColor(close, soundingColor) && !hasColor(close, otherSymbolColor),
               "Soundings and unselected symbols should stay hidden at close range");
        expect(hasColor(close, separateBuoyColor), "A nonoverlapping buoy should be visible at close range");
        expect(hasColor(close, firstBuoyColor) != hasColor(close, secondBuoyColor),
               "Overlapping buoy footprints should produce exactly one marker at close range");
    }

    renderer.setRelief({});
    const auto noDem = snapshot(renderer, {{0, 0}, 2, 0, 80});
    expect(hasColor(noDem, reliefAreaColor) && hasColor(noDem, labelColor) &&
           !hasColor(noDem, soundingColor) && !hasColor(noDem, otherSymbolColor),
           "Steep relief decluttering should also apply while the DEM is unavailable");
    renderer.removeChart(chart);
}

thread_local std::optional<std::size_t> allocationsBeforeFailure;

struct FailAllocation {
    explicit FailAllocation(std::size_t after) { allocationsBeforeFailure = after; }
    ~FailAllocation() { allocationsBeforeFailure.reset(); }
};

void testReliefReplacementAllocationFailure(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 1, 0, 70};
    constexpr Point centre{width / 2, height / 2};
    constexpr Point previousProbe{width / 2 + 125, height / 2};
    constexpr Point replacementProbe{width / 2 - 125, height / 2};
    const auto kept = surface({-40, -80, 40, 80}, 0, ReliefMaterial::land);
    const auto previous = surface({100, -80, 150, 80}, 0, ReliefMaterial::land);
    const auto replacement = surface({-150, -80, -100, 80}, 0, ReliefMaterial::land);
    renderer.setRelief({kept, previous});
    snapshot(renderer, view);
    expect(renderer.pick(centre).terrain && renderer.pick(previousProbe).terrain,
           "The original terrain must be resident and presented");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    for (std::size_t allocation = 0; allocation < 16; ++allocation) {
        std::vector<std::shared_ptr<const ReliefMesh>> next{kept, replacement};
        expect(renderer.draw(view), "A frame must submit before replacing its terrain");
        const auto gpuBytes = resources.snapshot().gpuBytes;
        try {
            const FailAllocation fault(allocation);
            renderer.setRelief(std::move(next));
        } catch (const std::bad_alloc&) {
            expect(resources.snapshot().gpuBytes == gpuBytes,
                   "A failed replacement released GPU resources belonging to the current terrain");
            snapshot(renderer, view);
            expect(renderer.pick(centre).terrain && renderer.pick(previousProbe).terrain &&
                       !renderer.pick(replacementProbe).terrain && renderer.geometryActivity().reliefUploads == uploads,
                   "A failed replacement must leave both original meshes visible and resident");
            continue;
        }
        expect(allocation > 0, "The fixture must fail at least one replacement allocation");
        snapshot(renderer, view);
        expect(renderer.pick(centre).terrain && !renderer.pick(previousProbe).terrain &&
                   renderer.pick(replacementProbe).terrain && renderer.geometryActivity().reliefUploads == uploads + 1,
               "A successful retry must upload only newly admitted geometry");
        renderer.setRelief({});
        return;
    }
    throw std::runtime_error("The fixture could not reach a successful terrain replacement");
}

double surfaceRow(const chart::Raster& image, int x) {
    const auto background = pixel(image, x, 0);
    int count = 0, total = 0;
    for (int y = 1; y < static_cast<int>(image.height); ++y) {
        if (pixel(image, x, y) != background) {
            ++count;
            total += y;
        }
    }
    expect(count > 0, "A relief elevation test surface was not visible");
    return static_cast<double>(total) / count;
}

void testExaggeration(chart::Renderer& renderer) {
    renderer.setRelief({surface({-160, -80, -100, 80}, 20), surface({-30, -80, 30, 80}, 0),
                        surface({100, -80, 160, 80}, -5)});
    const auto image = snapshot(renderer, {{0, 0}, 2, 0, 80});
    const double seaLevel = surfaceRow(image, width / 2);
    const double landRise = seaLevel - surfaceRow(image, width / 2 - 65);
    const double seabedDrop = surfaceRow(image, width / 2 + 65) - seaLevel;
    // At 2 m/px these shallow offsets measure about 20 px and 30 px
    // before the renderer tapers the displacement toward its screen limit.
    expect(landRise >= 18.5 && landRise <= 21, "Land projection should reflect the twofold elevation scale");
    expect(seabedDrop >= 28.3 && seabedDrop <= 31,
           "Shallow seabed projection should reflect the twelvefold depth scale");
}

// A deep tile retains visible lighting after the vertex shader has compressed
// its elevation displacement. Replacing its dense geometry with two triangles
// isolates the dense-normal sampling from the geometry reduction policy.
void testOffshoreLighting(chart::Renderer& renderer) {
    constexpr std::uint32_t n = 32, width = n + 3;
    constexpr double step = 100, half = n * step / 2;
    auto dense = std::make_shared<chart::ReliefMesh>();
    dense->bounds = {-half, -half, half, half};
    dense->minimumElevation = -5200;
    dense->maximumElevation = -4800;
    const auto heightAt = [](int x, int y) {
        return static_cast<float>(-5000 + 95 * std::sin(0.43 * x) + 75 * std::cos(0.53 * y));
    };
    for (int y = 0; y <= static_cast<int>(n); ++y) {
        for (int x = 0; x <= static_cast<int>(n); ++x) {
            const double nx = (heightAt(x - 1, y) - heightAt(x + 1, y)) / (2 * step);
            const double ny = (heightAt(x, y + 1) - heightAt(x, y - 1)) / (2 * step);
            const auto length = std::hypot(nx, ny, 1.0);
            dense->vertices.push_back({static_cast<float>(x * step - half), static_cast<float>(half - y * step),
                heightAt(x, y), static_cast<float>(nx / length), static_cast<float>(ny / length),
                static_cast<float>(1.0 / length), chart::ReliefMaterial::inferred, heightAt(x, y)});
        }
    }
    for (std::uint32_t y = 0; y < n; ++y) {
        for (std::uint32_t x = 0; x < n; ++x) {
            const auto a = y * (n + 1) + x, b = a + 1, c = a + n + 1, d = c + 1;
            dense->indices.insert(dense->indices.end(), {a, c, b, b, c, d});
        }
    }
    auto simplified = std::make_shared<chart::ReliefMesh>();
    simplified->bounds = dense->bounds;
    simplified->minimumElevation = dense->minimumElevation;
    simplified->maximumElevation = dense->maximumElevation;
    for (const auto i : {0U, n, n * (n + 1), n * (n + 1) + n}) {
        simplified->vertices.push_back(dense->vertices[i]);
    }
    simplified->indices = {0, 2, 1, 1, 2, 3};
    simplified->offshoreGrid.width = width;
    for (int y = -1; y <= static_cast<int>(n) + 1; ++y) {
        for (int x = -1; x <= static_cast<int>(n) + 1; ++x) {
            simplified->offshoreGrid.elevations.push_back(heightAt(x, y));
        }
    }
    for (const double rotation : {0.0, 37.0}) {
        const chart::View view{{0, 0}, 8, rotation, 70};
        renderer.setRelief({dense});
        const auto reference = snapshot(renderer, view);
        renderer.setRelief({simplified});
        const auto result = snapshot(renderer, view);
        const auto background = pixel(reference, 0, 0);
        unsigned compared = 0, low = 255, high = 0;
        for (unsigned y = 0; y < reference.height; ++y) {
            for (unsigned x = 0; x < reference.width; ++x) {
                if (pixel(reference, x, y) == background || pixel(result, x, y) == background) continue;
                const auto start = 4 * (y * reference.width + x);
                low = std::min<unsigned>(low, reference.rgba[start]);
                high = std::max<unsigned>(high, reference.rgba[start]);
                for (int c = 0; c < 3; ++c) {
                    expect(std::abs(int(result.rgba[start + c]) - int(reference.rgba[start + c])) <= 2,
                           "Offshore normal texture changed dense relief lighting");
                }
                ++compared;
            }
        }
        expect(compared > 4000 && high > low + 20, "Offshore lighting fixture must cover a shaded surface");
    }
    renderer.setRelief({});
}

void testResidentOffshorePipeline() {
    using namespace chart;
    constexpr std::size_t pixels = width * height;
    const std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Offshore multisampling test", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                         width, height, SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE), SDL_DestroyWindow);
    if (!window) throw std::runtime_error(SDL_GetError());
    const auto resources = std::make_shared<ResourceManager>();
    Renderer renderer(window.get(), {.samples = 4, .resources = resources});
    auto mesh = surface({-3000, -3000, 3000, 3000}, -3500);
    mesh->offshoreGrid.width = 5;
    mesh->offshoreGrid.elevations.assign(25, -3500);
    renderer.setRelief({mesh});
    const View view{{0, 0}, 8, 0, 70};
    for (int frame = 0; frame < 3; ++frame) snapshot(renderer, view);
    const auto before = resources->snapshot();
    constexpr auto attachments = static_cast<std::size_t>(ResourceKind::gpuOther);
    // Some devices cannot create multisampled relief in the first place.
    if (before.bytes[attachments] < pixels * 16) return;
    // Growing the drawable under pressure leaves the old attachment budget
    // available. That admits single-sample depth and readback at the new size.
    auto pressure = resources->tryReserve(ResourceKind::gpuOther,
        before.budget.gpuBytes - before.gpuBytes - (128U << 10));
    expect(pressure.has_value(), "Could not set up multisample attachment pressure");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    SDL_SetWindowSize(window.get(), 1120, 700);
    SDL_PumpEvents();
    renderer.resize();
    const auto result = snapshot(renderer, view);
    const auto singleSampleAttachments = resources->snapshot().bytes[attachments] - pressure->bytes();
    expect(result.width > width && result.height > height &&
               singleSampleAttachments > 0 && singleSampleAttachments < before.bytes[attachments] &&
               renderer.geometryActivity().reliefUploads == uploads &&
               pixel(result, result.width / 2, result.height * 3 / 4) != pixel(result, 0, 0),
           "Resident offshore terrain must still draw after the single-sample fallback");
}

void testChartedMaterials(chart::Renderer& renderer) {
    renderer.setRelief({surface({-220, -80, -100, 80}, 0, chart::ReliefMaterial::land),
                        surface({-50, -80, 50, 80}, 0),
                        surface({100, -80, 220, 80}, 2, chart::ReliefMaterial::water)});
    const auto image = snapshot(renderer, {{0, 0}, 2, 0, 80});
    const auto dry = pixel(image, width / 2 - 80, height / 2);
    const auto seaLevel = pixel(image, width / 2, height / 2);
    const auto drying = pixel(image, width / 2 + 80, height / 2);
    expect((dry & 0xffU) > ((dry >> 16) & 0xffU) && dry != seaLevel,
           "Charted dry land at zero elevation should keep the land color");
    expect(drying == seaLevel && drying != pixel(image, 0, 0),
           "A charted drying area above zero should keep the shallow seabed color");
}

void testInferredCoastlineAfterNormalization(chart::Renderer& renderer) {
    // The target frame puts the whole rectangle above zero. In the source
    // frame both triangles cross zero through the middle of the rectangle.
    auto translated = surface({-200, -160, 200, 160}, 8);
    for (auto& vertex : translated->vertices) vertex.classificationElevation = vertex.x * 0.05F;
    renderer.setRelief({translated});
    const auto image = snapshot(renderer, {{0, 0}, 2, 0, 80});
    const auto center = static_cast<int>(surfaceRow(image, width / 2));
    for (int row : {center - 4, center + 4}) {
        const auto water = pixel(image, width / 2 - 40, row);
        const auto land = pixel(image, width / 2 + 40, row);
        expect(water != pixel(image, 0, 0) && land != pixel(image, 0, 0) && water != land &&
               ((water >> 16) & 0xffU) > (water & 0xffU) && (land & 0xffU) > ((land >> 16) & 0xffU),
               "An inferred coastline must cross triangle interiors in the source elevation frame");
    }
}

void testSteepShoreline(chart::Renderer& renderer) {
    const chart::Bounds bounds{-280, -180, 280, 180};
    const chart::View standardView{{0, 0}, 2, 0, 60};
    const chart::View steepView{{0, 0}, 2, 0, 80};
    for (const bool withDem : {false, true}) {
        if (withDem) renderer.setRelief({surface(bounds, 0)});
        else renderer.setRelief({});
        const auto standard = snapshot(renderer, standardView);
        const auto unmarked = snapshot(renderer, steepView);

        auto mesh = withDem ? surface(bounds, 0) : std::make_shared<chart::ReliefMesh>();
        mesh->bounds = bounds;
        mesh->shorelines = {{-180, 55, 0, 0, 0, 1}, {180, 55, 0, 0, 0, 1}};
        renderer.setRelief({mesh});
        expect(snapshot(renderer, standardView).rgba == standard.rgba,
               "The steep shoreline pass should leave the standard chart unchanged");

        const auto marked = snapshot(renderer, steepView);
        // At 2 m/px with 80-degree tilt, the encoded zero-height shoreline
        // projects near row 195 independently of any relief exaggeration.
        int coastPixels = 0;
        for (int y = 190; y < 201; ++y) {
            for (int x = 240; x < 400; ++x) {
                coastPixels += pixel(marked, x, y) != pixel(unmarked, x, y);
            }
        }
        expect(coastPixels > 30, "The original shoreline should remain visible at water level in steep relief");
        if (!withDem) {
            auto translucent = steepView;
            translucent.relief.opacity = 0.5F;
            const auto muted = snapshot(renderer, translucent);
            expect(muted.rgba != unmarked.rgba && muted.rgba != marked.rgba,
                   "Reducing terrain opacity must also reduce the shoreline opacity");
            translucent.relief.opacity = 0.0F;
            expect(snapshot(renderer, translucent).rgba == unmarked.rgba,
                   "Zero terrain opacity must hide the relief shoreline");
        }
    }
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

void testWorldOverview(chart::Renderer& renderer) {
    constexpr auto background = chart::color(148, 174, 188);
    constexpr auto coverage = chart::color(65, 165, 210);
    constexpr std::array<std::uint8_t, 4> rasterPixel{220, 85, 105, 255};
    constexpr auto rasterInk = chart::color(rasterPixel[0], rasterPixel[1], rasterPixel[2]);
    renderer.setRelief({});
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
    std::array<std::size_t, 3> tagged{};
    std::size_t vertices = 0;
    chart::streamCharts(sources, [&](chart::Chart cell) {
        for (const auto& tile : cell.tiles) {
            vertices += tile.vertices.size();
            for (const auto& range : tile.reliefRanges) {
                switch (range.kind) {
                case chart::ReliefKind::area: tagged[0] += range.vertexCount; break;
                case chart::ReliefKind::geographicLabel: tagged[1] += range.vertexCount; break;
                case chart::ReliefKind::buoy: tagged[2] += range.vertexCount; break;
                }
            }
        }
    });
    expect(tagged[0] > 0 && tagged[1] > 0 && tagged[2] > 0,
           "The Boston ENC should provide relief areas, geographical labels and buoys");
    expect(tagged[0] + tagged[1] + tagged[2] < vertices,
           "The Boston ENC should omit soundings and other chart content from its relief metadata");
}

void testDynamicOverlays(chart::Renderer& renderer, const chart::Chart& fixture,
                         const chart::ResourceManager& resources) {
    using namespace chart;
    const std::array<const Chart*, 1> active{&fixture};
    renderer.addChart(fixture);
    renderer.setActiveCharts(active);
    renderer.setRelief({surface({-900, -900, 900, 900}, 18)});
    const View view{{0, 0}, 2, 37, 72};
    const Point size{width, height};
    const ChartCoordinates coordinates(view, size, size);
    snapshot(renderer, view);
    const auto before = snapshot(renderer, view);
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
    renderer.setRelief({});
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
        for (auto& vertex : std::span{tile.vertices}.subspan(firstVertex)) {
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
        for (auto& vertex : std::span{marks.vertices}.subspan(first)) vertex.u = vertex.v = uv;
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
               visible.front().ordinal == 31,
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
    testCrowdedHazards(renderer, generation);
    testHarbourDetailMarks(renderer, generation);
    testOffscreenSectorCoverage(renderer, generation, false);
    testOffscreenSectorCoverage(renderer, generation, true);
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
    renderer.removeChart(*replacement);
}

void testDriverRasterAllocationFailure(chart::Renderer& renderer) {
    using namespace chart;
    constexpr auto rasterColor = color(181, 71, 34);
    const Bounds bounds{-160, -110, 160, 110};
    const View view{{0, 0}, 1};
    const auto raster = std::make_shared<ChartRasterPage>();
    raster->raster = {bounds, 1, 1, {181, 71, 34, 255}};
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
    const auto background = at(snapshot(renderer, panned), exposed);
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
        renderer.setActiveCharts(activation.plan().drawOrder(), activation.plan().presentedRasterViewport);
    };
    add(overview);
    add(oldDetail);
    activation.setDesired(desiredCharts(1, viewport, firstSelection, pinned));
    update();
    snapshot(renderer, original);

    const auto intermediate = [&] {
        const auto image = snapshot(renderer, panned);
        expect(at(image, overlap) == color(230, 100, 30) && renderer.pick(overlap).rasterChart == oldDetail &&
               at(image, retainedCoarse) == color(30, 120, 180) && renderer.pick(retainedCoarse).rasterChart == overview &&
               at(image, exposed) == background && !renderer.pick(exposed).rasterChart,
               "A panned strip changed raster scales before the complete raster layer was available");
    };
    intermediate();
    activation.setDesired(desiredCharts(2, next, nextSelection, pinned));
    update();
    intermediate();
    add(coast);
    update();
    intermediate();

    const View zoomed{panned.center, 2};
    snapshot(renderer, zoomed);
    expect(renderer.pick(exposed).rasterChart == overview,
           "A different zoom should display available raster coverage while the replacement loads");
    const auto narrower = noaaViewport(panned, {size.x - 20, size.y});
    activation.setDesired(desiredCharts(3, narrower, nextSelection, pinned));
    update();
    intermediate();

    activation.markResourceLimited(oldDetail->id(), 3);
    update();
    expect(std::ranges::find(activation.plan().resourceLimited, oldDetail->id()) !=
               activation.plan().resourceLimited.end(),
           "Retryable raster pressure must still be reported to the UI");
    intermediate();
    activation.finishViewport(2);
    update();
    intermediate();
    remove(oldDetail);
    update();
    expect(at(snapshot(renderer, panned), exposed) == background && !renderer.pick(exposed).rasterChart,
           "Retiring a pinned sheet to retry its admission must keep the new raster strip closed");
    activation.finishViewport(3);
    update();
    expect(at(snapshot(renderer, panned), exposed) == color(120, 30, 180) &&
           renderer.pick(exposed).rasterChart == coast,
           "A memory-limited sheet must release the pan handoff and leave the usable sheets visible");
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

    const auto reused = legacy({206, 29, 133, 255});
    renderer.removeChart(*finer);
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

void testReliefAdmissionAfterPan(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View center{{0, 0}, 1, 0, 70};
    const View near{{-1000, 0}, 1, 0, 70};
    const View far{{2200, 0}, 1, 0, 70};
    const auto tile = [](View view) {
        return surface({view.center.x - 60, -60, view.center.x + 60, 60}, 0, ReliefMaterial::land);
    };
    constexpr Point probe{width / 2, height / 2};
    renderer.setRelief({tile(near), tile(far), tile(center)});
    snapshot(renderer, far);
    snapshot(renderer, near);
    expect(renderer.pick(probe).terrain.has_value(), "Fixture relief did not paint");
    const auto uploads = renderer.geometryActivity().reliefUploads;
    const auto account = resources.snapshot();
    auto pressure = resources.tryReserve(ResourceKind::gpuOther, account.budget.gpuBytes - account.gpuBytes,
                                         Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture did not fill the GPU memory budget");

    snapshot(renderer, center);
    expect(renderer.pick(probe).terrain.has_value() && renderer.visibilityReport().resourceLimitedRelief == 0 &&
           renderer.geometryActivity().reliefUploads == uploads + 1,
           "Offscreen GPU terrain blocked a visible relief tile");
    pressure.reset();
    snapshot(renderer, near);
    expect(renderer.geometryActivity().reliefUploads == uploads + 1,
           "Terrain admission should prefer evicting the farther offscreen tile");
    snapshot(renderer, far);
    expect(renderer.geometryActivity().reliefUploads == uploads + 2,
           "Evicted GPU terrain should be uploaded on return");
    renderer.setRelief({});

    snapshot(renderer, center);
    snapshot(renderer, center);
    const auto idle = resources.snapshot();
    pressure = resources.tryReserve(ResourceKind::gpuOther, idle.budget.gpuBytes - idle.gpuBytes,
                                    Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture did not exhaust GPU memory at the stationary view");
    renderer.setRelief({tile(center)});
    snapshot(renderer, center);
    expect(renderer.visibilityReport().resourceLimitedRelief == 1 && !renderer.pick(probe).terrain.has_value(),
           "Fixture terrain must be denied under GPU pressure");
    auto cpu = resources.tryReserve(ResourceKind::decodedChart, 4096);
    expect(cpu.has_value(), "Fixture could not obtain unrelated CPU memory");
    cpu.reset();
    expect(!renderer.reliefUploadMayRetry(), "Relief must wait if GPU memory headroom is unchanged");
    pressure.reset();
    expect(renderer.reliefUploadMayRetry(), "Released GPU memory must allow a stationary relief retry");
    snapshot(renderer, center);
    expect(renderer.visibilityReport().resourceLimitedRelief == 0 && renderer.pick(probe).terrain.has_value() &&
           !renderer.reliefUploadMayRetry(), "The stationary relief retry did not complete");
    renderer.setRelief({});
}

void testReliefRetryAfterChartRetirement(chart::Renderer& renderer, const chart::ResourceManager& resources) {
    using namespace chart;
    const View view{{0, 0}, 1, 0, 70};
    constexpr Point probe{width / 2, height / 2};
    constexpr auto geometry = static_cast<std::size_t>(ResourceKind::gpuGeometry);
    snapshot(renderer, view);
    snapshot(renderer, view);
    const auto idle = resources.snapshot().bytes[geometry];

    auto chart = testChart();
    // Give the retiring chart its own page without adding fragment work.
    chart.tiles.resize(1);
    chart.tiles.front().vertices.resize(150'000);
    renderer.addChart(chart);
    const std::array<const Chart*, 1> active{&chart};
    renderer.setActiveCharts(active);
    snapshot(renderer, view);
    const auto occupied = resources.snapshot();
    expect(occupied.bytes[geometry] > idle, "Fixture did not allocate a GPU chart geometry page");
    const auto pressure = resources.tryReserve(ResourceKind::gpuOther, occupied.budget.gpuBytes - occupied.gpuBytes,
                                               Priority::criticalOverlay);
    expect(pressure.has_value(), "Fixture did not exhaust GPU memory with the chart page resident");

    renderer.removeChart(chart);
    renderer.setRelief({surface({-60, -60, 60, 60}, 0, ReliefMaterial::land)});
    snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedRelief == 1 && !renderer.pick(probe).terrain.has_value() &&
           resources.snapshot().bytes[geometry] == occupied.bytes[geometry],
           "The retired chart page must block the first relief draw");
    expect(renderer.reliefUploadMayRetry() && resources.snapshot().bytes[geometry] == idle,
           "A completed retired chart page should free memory for the idle relief retry");
    snapshot(renderer, view);
    expect(renderer.visibilityReport().resourceLimitedRelief == 0 && renderer.pick(probe).terrain.has_value(),
           "Released chart geometry memory did not restore stationary relief");
    renderer.setRelief({});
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

} // namespace

// GNU-compatible linker wrappers for scalar operator new in the test binary.
extern "C" void* __real__Znwm(std::size_t size);
extern "C" void* __wrap__Znwm(std::size_t size) {
    if (allocationsBeforeFailure && *allocationsBeforeFailure == 0) {
        allocationsBeforeFailure.reset();
        throw std::bad_alloc{};
    }
    if (allocationsBeforeFailure) --*allocationsBeforeFailure;
    return __real__Znwm(size);
}


namespace {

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
    const auto shoreline = snapshot(renderer, view);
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
    const auto chartedShoreline = snapshot(renderer, view);
    expect(!landAt(chartedShoreline, width * 3 / 5) && landAt(chartedShoreline, width * 9 / 10),
           "Explicit drying and land material must take precedence over the sign of height");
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
    const auto setDistance = [&](double fraction) {
        const auto band = terrainLodEnd(child->id.zoom);
        view.relief.lodErrorPixels = static_cast<float>(band * fraction /
            (terrainLodRangeScale * HeightTile::intervals * view.metersPerPixel));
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

    setDistance(0.92);
    const auto middle = snapshot(renderer, view);
    setDistance(1.05);
    const auto far = snapshot(renderer, view);
    expect(!renderer.presentedTerrainTile(child->id, child.get()),
           "A child fully morphed to its parent cannot replace an independent terrain source");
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
        testGpuHeightTiles(window.get());
        testTerrainDistanceMorph(window.get());
        const auto fixture = testChart();
        const auto resources = std::make_shared<chart::ResourceManager>();
        chart::Renderer renderer(window.get(), {.samples = 1, .resources = resources});
        testReliefReplacementAllocationFailure(renderer, *resources);
        testReliefTiltContinuity(renderer);
        testDraftReliefComposition(renderer);
        testEmptyDatumFillProtection(renderer);
        testReliefEdgeFeather(renderer);
        testReliefFeatherOcclusion(renderer);
        testDecluttering(renderer, fixture);
        testExaggeration(renderer);
        testChartedMaterials(renderer);
        testOffshoreLighting(renderer);
        testResidentOffshorePipeline();
        testInferredCoastlineAfterNormalization(renderer);
        testSteepShoreline(renderer);
        testPaletteSwitch(renderer);
        testWorldOverview(renderer);
        testPresentedPicking(renderer, window.get());
        testAnnotationPriorityAtCapacity(renderer);
        testChartRasterPages(renderer);
        testChartRasterTiles(renderer);
        testDriverRasterAllocationFailure(renderer);
        testRasterPanHandoff(renderer);
        testChartRasterReplacementUnderPressure(renderer, *resources);
        testDynamicOverlays(renderer, fixture, *resources);
        testMultipartHighlightAtDateline(renderer);
        testCriticalRasterAdmission(renderer, *resources);
        testScreenOverlayAntialiasing(renderer);
        testOverlayReplacementUnderPressure(renderer, *resources);
        testPresentedOverlayAvailability(renderer, *resources);
        testVectorAdmissionAfterRasterPan(renderer, *resources);
        testReliefAdmissionAfterPan(renderer, *resources);
        testReliefRetryAfterChartRetirement(renderer, *resources);
        testDraftYieldsToEncUnderGpuPressure();
        testBasemapComposition(renderer);
        testBasemapGpuPressure();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
