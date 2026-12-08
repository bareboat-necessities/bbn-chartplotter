#include "charts/cache.hpp"
#include "charts/cache_pruning.hpp"
#include "core/navigation.hpp"
#include "noaa/noaa_catalog.hpp"
#include "noaa/noaa_raster.hpp"
#include "portrayal/portrayal.hpp"
#include "util/xxhash64.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <string>

#include <unistd.h>

namespace {

namespace fs = std::filesystem;

void expect(bool value, const char* message) {
    if (!value) {
        throw std::runtime_error(message);
    }
}

bool close(double a, double b) {
    return std::abs(a - b) < 1e-7;
}

void testNavigation() {
    chart::Navigation navigation;
    navigation.fit({-4000, -2000, 4000, 2000}, {1000, 500});
    const chart::Point original{720, 150};
    const auto expected = navigation.worldAt(original);
    navigation.zoom(0.5, original);
    auto actual = navigation.worldAt(original);
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Mouse zoom moved its anchor");

    const chart::Point destination{580, 360};
    navigation.transform(1.4, original, destination);
    actual = navigation.worldAt(destination);
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Pinch moved its anchor");

    navigation.pan({-100, 40});
    actual = navigation.worldAt({destination.x - 100, destination.y + 40});
    expect(close(expected.x, actual.x) && close(expected.y, actual.y), "Drag moved its anchor");

    const chart::Chart east{"east", {chart::worldWidth * 0.5 - 100.0, -50.0,
                                       chart::worldWidth * 0.5 - 10.0, 50.0}, 0, 0, {}};
    const chart::Chart west{"west", {-chart::worldWidth * 0.5 + 10.0, -50.0,
                                       -chart::worldWidth * 0.5 + 100.0, 50.0}, 0, 0, {}};
    const std::array cellBounds{east.bounds, west.bounds};
    const auto bounds = chart::combinedBounds(cellBounds);
    expect(close(bounds.east - bounds.west, 200.0), "Initial extent crossed the long way around the world");
    navigation.fit(bounds, {500, 200});
    expect(close(std::abs(navigation.view().center.x), chart::worldWidth * 0.5), "Wrong dateline center");
}

void testOrientation() {
    const chart::Point viewport{1000, 500};
    chart::Navigation navigation;
    navigation.restore({{0, 0}, 1, 90, 60}, viewport);
    const auto right = navigation.worldAt({600, 250});
    const auto down = navigation.worldAt({500, 300});
    expect(close(right.x, 0) && close(right.y, 100), "Clockwise rotation did not turn north to the right");
    expect(close(down.x, 100) && close(down.y, 0), "Tilt did not compress the rotated vertical axis");

    const auto bounds = chart::viewportBounds(navigation.view(), viewport);
    expect(close(bounds.west, -500) && close(bounds.east, 500) &&
           close(bounds.south, -500) && close(bounds.north, 500),
           "The visible bounds did not account for rotation and tilt");

    const chart::Point anchor{690, 340};
    const chart::Point destination{235, 110};
    const auto anchored = navigation.worldAt(anchor);
    navigation.orient(125, -35, anchor);
    auto actual = navigation.worldAt(anchor);
    expect(close(actual.x, anchored.x) && close(actual.y, anchored.y), "Orientation moved its anchor");
    navigation.transform(0.5, anchor, destination, -80, 100);
    actual = navigation.worldAt(destination);
    expect(close(actual.x, anchored.x) && close(actual.y, anchored.y),
           "A simultaneous drag, zoom, and reorientation moved its anchor");
    expect(close(navigation.view().rotation, 135) && close(navigation.view().tilt, 80),
           "Rotation did not wrap or tilt did not clamp");

    navigation.restore({{0, 0}, 1, 0, 80}, viewport);
    const auto steepBounds = chart::viewportBounds(navigation.view(), viewport);
    const auto lowerEdge = navigation.worldAt({viewport.x * 0.5, viewport.y});
    expect(close(steepBounds.west, -500) && close(steepBounds.east, 500) &&
           close(steepBounds.south, lowerEdge.y) && steepBounds.south < -1000 &&
           close(steepBounds.north, -lowerEdge.y), "The 80-degree footprint omitted visible terrain");

    navigation.restore({chart::mercator(179.9, 42), 250, 25, 50}, viewport);
    const auto noaa = chart::noaaViewport(navigation.view(), viewport);
    expect(noaa.area.west > noaa.area.east, "The oriented NOAA viewport lost its antimeridian crossing");
    for (const auto& corner : {chart::Point{0, 0}, chart::Point{viewport.x, 0},
                               chart::Point{0, viewport.y}, viewport}) {
        const auto world = navigation.worldAt(corner);
        const double longitude = std::remainder(world.x * (360.0 / chart::worldWidth), 360.0);
        const double latitude = std::atan(std::sinh(world.y * (2.0 * std::numbers::pi / chart::worldWidth))) *
                                (180.0 / std::numbers::pi);
        constexpr double tolerance = 1e-7;
        expect((longitude >= noaa.area.west - tolerance || longitude <= noaa.area.east + tolerance) &&
               latitude >= noaa.area.south - tolerance && latitude <= noaa.area.north + tolerance,
               "The oriented NOAA viewport omitted a visible corner");
    }
}

void testNoaaArea(const fs::path& root) {
    const auto wrapped = chart::parseNoaaArea("170,51,-170,55");
    expect(wrapped.west == 170 && wrapped.east == -170, "Area parsing lost the dateline");
    for (const auto* invalid : {"-71,42,42", "-71,42,-70,42", "181,40,-70,42", "-71,42,-70,43,7"}) {
        bool rejected = false;
        try {
            (void)chart::parseNoaaArea(invalid);
        } catch (const std::invalid_argument&) {
            rejected = true;
        }
        expect(rejected, "Accepted malformed NOAA chart area");
    }

    fs::create_directories(root / "noaa");
    {
        std::ofstream catalog(root / "noaa" / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 5\n"
                << "US5TESTA 175 53 178 54\n"
                << "US2TESTA 173 51 181 55\n"
                << "US5TESTA -179 52 -176 54\n"
                << "US5TESTB -175 52 -171 54\n"
                << "US5TESTC -155 51 -150 55\n";
    }
    const auto cells = chart::noaaCellsForArea(wrapped, root, false, true);
    expect(cells == std::vector<std::string>{"US2TESTA", "US5TESTA", "US5TESTB"},
        "Area selection missed dateline coverage, duplicate removal, or chart ordering");
}

void testNoaaPrefetch(const fs::path& root) {
    const auto downloads = root / "noaa";
    fs::create_directories(downloads);
    {
        std::ofstream catalog(downloads / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 14\n"
                << "US1OVERV -180 -85 180 85\n"
                << "US5VISIB -70.1 41.9 -69.9 42.1\n"
                << "US5NEARV -71 42.06 -70.05 42.14\n"
                << "US5CENVA -70.02 42.089 -69.98 42.1\n"
                << "US6LOCAL -70.01 42.03 -69.99 42.04\n"
                << "US5BROAD -72 42.3 -50 42.6\n"
                << "US5NEARA -70.02 42.4 -69.98 42.5\n"
                << "US5NEARB -70.02 42.4 -69.98 42.5\n"
                << "US5NEARA -70.02 43.4 -69.98 43.5\n"
                << "US5EDGEA -70.02 45.3 -69.98 45.4\n"
                << "US5FARAA -70.02 45.36 -69.98 45.5\n"
                << "US5WRAPD -173 80.05 -172 80.1\n"
                << "US5WRAPE 175 81 176 81.1\n"
                << "US5WRAPF -152 80.2 -151 80.5\n";
    }
    const chart::NoaaViewport harbor{{-70.1, 41.9, -69.9, 42.1}, 5};
    const auto selected = chart::noaaCellsForViewportAndNearby(harbor, root, false, false);
    expect(selected.visible == std::vector<std::string>{"US1OVERV", "US5VISIB", "US5NEARV", "US5CENVA"},
        "Visible cells were not selected by usage band and nearest coverage");
    expect(selected.nearby == std::vector<std::string>{"US6LOCAL", "US5BROAD", "US5NEARA", "US5NEARB", "US5EDGEA"},
        "Nearby cells missed the 200 NM radius, nearest coverage order, or duplicate removal");

    const auto center = chart::mercator(179.9, 80.0);
    const auto world = chart::noaaViewport({center, chart::worldWidth / 1000}, {1000, 600});
    expect(world.area.west == -180.0 && world.area.east == 180.0, "Expected a whole-world viewport");
    const auto wrapped = chart::noaaCellsForViewportAndNearby(world, root, false, false);
    expect(wrapped.nearby == std::vector<std::string>{"US5WRAPE", "US5WRAPD"},
        "Nearby cells missed the actual viewport center or high-latitude antimeridian coverage");

    for (const auto* cell : {"US1OVERV", "US5VISIB", "US5BROAD", "US5EDGEA"}) {
        std::ofstream archive(downloads / (std::string(cell) + ".zip"));
    }
    const auto offline = chart::noaaCellsForViewportAndNearby(harbor, root, false, true);
    expect(offline.visible == std::vector<std::string>{"US1OVERV", "US5VISIB"} &&
            offline.nearby == std::vector<std::string>{"US5BROAD", "US5EDGEA"},
        "Offline selection included cells without cached ZIPs");
}

void testOfflineCoverage(const fs::path& root) {
    const auto downloads = root / "noaa";
    fs::create_directories(downloads);
    {
        std::ofstream catalog(downloads / "catalog-v1.txt");
        catalog << "NOAA-ENC-COVERAGE-1 5\n"
                << "US3WESTA 179 -1 180 0\n"
                << "US4WESTB 179 0 180 1\n"
                << "US5WESTC 179.2 -0.5 179.8 0.5\n"
                << "US5EASTA -180 -1 -179 1\n"
                << "US6EASTB -179.8 -0.8 -179.2 0.8\n";
    }
    for (const auto* cell : {"US3WESTA", "US4WESTB", "US5WESTC", "US5EASTA", "US6EASTB"}) {
        std::ofstream archive(downloads / (std::string(cell) + ".zip"));
    }
    const chart::NoaaViewport viewport{{179, -1, -179, 1}, 4};
    const std::vector<std::string> normal{"US3WESTA", "US4WESTB"};
    const std::vector<std::string> offline{"US3WESTA", "US4WESTB", "US5EASTA"};
    expect(chart::noaaCellsForViewport(viewport, root, false, false) == normal,
           "Online viewport selection bypassed the requested scale bands");
    expect(chart::noaaCellsForViewport(viewport, root, false, true) == offline,
           "Offline coverage missed a cached gap or loaded a redundant detail cell");
    expect(chart::noaaCellsForViewportAndNearby(viewport, root, false, true).visible == offline,
           "Offline viewport tracking lost the cached gap across the antimeridian");
}

void testNoaaSession(const fs::path& root) {
    expect(!chart::readNoaaSession(root), "A missing NOAA session should fall back to normal startup");
    const chart::NoaaSession source{{{-7900000.123456789, 5200000.987654321}, 3.141592653589793,
                                    -64.5, 80},
                                    {"US5BOSCD", "US5BOSCE"}};
    chart::writeNoaaSession(root, source);
    const auto restored = chart::readNoaaSession(root);
    expect(restored && restored->view.center.x == source.view.center.x &&
           restored->view.center.y == source.view.center.y &&
           restored->view.metersPerPixel == source.view.metersPerPixel &&
           restored->view.rotation == source.view.rotation && restored->view.tilt == source.view.tilt &&
           restored->cells == source.cells,
           "The cached NOAA session changed the viewport or chart IDs");
    std::ofstream(root / "last-noaa-view", std::ios::app) << "unexpected-data\n";
    expect(!chart::readNoaaSession(root), "Accepted a malformed NOAA session");
    std::ofstream(root / "last-noaa-view") << "NOAA-INTERACTIVE-VIEW-1\n-7900000 5200000 3 1\nUS5BOSCD\n";
    const auto legacy = chart::readNoaaSession(root);
    expect(legacy && legacy->view.rotation == 0 && legacy->view.tilt == 0 &&
           legacy->cells == std::vector<std::string>{"US5BOSCD"},
           "A legacy NOAA session did not restore as north-up and level");
}

void testCache(const fs::path& path) {
    const std::array<chart::Vertex, 6> vertices{{
        {0, 0, 0, 0, chart::color(70, 20, 200)},
        {4, 0, 2, 0, chart::color(70, 20, 201)},
        {0, 4, 0, 2, chart::color(70, 20, 202)},
        {0, 0, 0, 0, chart::color(255, 255, 255), 0.25F, 0.5F, -3.0F},
        {0, 0, 2, 0, chart::color(255, 255, 255), 0.75F, 0.5F, -3.0F},
        {0, 0, 0, 2, chart::color(255, 255, 255), 0.25F, 1.0F, -3.0F}
    }};
    const chart::Bounds bounds{100.0, 200.0, 104.0, 204.0};
    const chart::Chart source{
        "US5CACHE", bounds, 25000, 5,
        {{{100.0, 200.0}, bounds, 7, 12.0F, {vertices.begin(), vertices.end()},
            {{chart::ReliefKind::area, 0, 3}, {chart::ReliefKind::buoy, 3, 3}}}},
        std::make_shared<const chart::SymbolAtlas>(chart::SymbolAtlas{{0, 0, 0, 255}, 1, 1})
    };
    chart::writeCache(path, source);
    const auto restored = chart::readCache(path);
    expect(restored.name == source.name && restored.compilationScale == source.compilationScale &&
        restored.usageBand == source.usageBand && restored.bounds.north == source.bounds.north,
        "Cached chart metadata changed");
    expect(restored.tiles.size() == 1 && restored.tiles.front().vertices.size() == vertices.size() &&
        restored.tiles.front().vertices[2].offsetY == vertices[2].offsetY &&
        restored.tiles.front().vertices[2].rgba == vertices[2].rgba, "Cached chart vertices changed");
    const auto& solid = restored.tiles.front().vertices.front();
    const auto& textured = restored.tiles.front().vertices.back();
    expect(solid.u == -1 && solid.v == 0 && solid.offsetScale == 0, "Solid vertex defaults changed");
    expect(textured.u == vertices.back().u && textured.v == vertices.back().v &&
        textured.offsetScale == vertices.back().offsetScale, "Cached atlas vertex changed");
    const auto& ranges = restored.tiles.front().reliefRanges;
    expect(ranges.size() == 2 && ranges.front().kind == chart::ReliefKind::area &&
        ranges.back().kind == chart::ReliefKind::buoy && ranges.back().firstVertex == 3 &&
        ranges.back().vertexCount == 3, "Cached steep relief feature ranges changed");
    expect(!restored.atlas, "The source loader must attach the shared atlas after reading each chart");

    auto invalid = source;
    auto& vertex = invalid.tiles.front().vertices.back();
    auto rejectsWrite = [&]() {
        try {
            chart::writeCache(path, invalid);
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    vertex.v = 1.5F;
    expect(rejectsWrite(), "Accepted out-of-range atlas coordinates");
    vertex = vertices.back();
    vertex.offsetScale = std::numeric_limits<float>::infinity();
    expect(rejectsWrite(), "Accepted a non-finite reference scale");
    vertex = vertices.front();
    expect(rejectsWrite(), "Accepted mixed solid and atlas vertices in the same triangle");
    vertex = vertices.back();
    auto& range = invalid.tiles.front().reliefRanges.back();
    range.firstVertex = 0;
    expect(rejectsWrite(), "Accepted overlapping relief features");
    range.firstVertex = 3;
    range.vertexCount = 6;
    expect(rejectsWrite(), "Accepted a relief range beyond the tile vertices");
    range.vertexCount = 3;
    range.kind = static_cast<chart::ReliefKind>(255);
    expect(rejectsWrite(), "Accepted an unknown relief feature kind");
    range.kind = chart::ReliefKind::geographicLabel;
    vertex.x += 1;
    expect(rejectsWrite(), "Accepted a relief label with inconsistent anchors");
    expect(chart::readCache(path).tiles.front().vertices.back().u == vertices.back().u,
        "Failed cache writes replaced the previous mesh");

    auto rejects = [&]() {
        try {
            (void)chart::readCache(path);
            return false;
        } catch (const std::exception&) {
            return true;
        }
    };

    {
        std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
        file.seekg(-8, std::ios::end);
        char byte{};
        file.get(byte);
        file.seekp(-1, std::ios::cur);
        file.put(static_cast<char>(byte ^ 1));
        expect(static_cast<bool>(file), "Could not corrupt cache fixture");
    }
    expect(rejects(), "Accepted corrupt mesh");

    chart::writeCache(path, source);
    fs::resize_file(path, fs::file_size(path) - 1);
    expect(rejects(), "Accepted truncated mesh");

    // Failed writes and replacements leave no staged files beside the mesh.
    for (const auto& entry : fs::directory_iterator(path.parent_path())) {
        expect(entry.path() == path, "A cache write left a staged file behind");
    }
}

// Version 5 lists each tile's distinct vertices once. Triangles that share
// corners, as filled areas do, must still come back exactly as written.
void testCompactCache(const fs::path& path) {
    std::vector<chart::Vertex> vertices;
    for (int row = 0; row < 200; ++row) {
        for (int column = 0; column < 200; ++column) {
            const auto x = static_cast<float>(column), y = static_cast<float>(row);
            const auto rgba = chart::color(static_cast<unsigned>(row % 7), 40, 90);
            for (const auto& corner : {std::array{x, y}, {x + 1, y}, {x, y + 1},
                                       {x + 1, y}, {x + 1, y + 1}, {x, y + 1}}) {
                vertices.push_back({corner[0], corner[1], 0, 0, rgba});
            }
        }
    }
    // A pixel-sized mark and a world-sized symbol keep every attribute.
    vertices.push_back({5, 5, -0.0F, 1.5F, chart::color(11, 22, 33, 128)});
    vertices.push_back({5, 5, 2.0F, 0, chart::color(11, 22, 33, 128)});
    vertices.push_back({5, 5, 0, 2.0F, chart::color(11, 22, 33, 128)});
    vertices.push_back({7, 7, 0, 0, chart::color(255, 255, 255), 0.25F, 0.5F, 3.0F});
    vertices.push_back({7, 7, 2, 0, chart::color(255, 255, 255), 0.75F, 0.5F, 3.0F});
    vertices.push_back({7, 7, 0, 2, chart::color(255, 255, 255), 0.25F, 1.0F, 3.0F});
    const chart::Bounds bounds{0, 0, 201, 201};
    chart::Chart source{"US5SHARE", bounds, 12000, 5, {}};
    source.tiles.push_back({{1000, 2000}, bounds, 3, 0, vertices, {{chart::ReliefKind::area, 0, 240000}}});
    chart::writeCache(path, source);
    expect(fs::file_size(path) < vertices.size() * sizeof(chart::Vertex) / 20,
           "Shared vertices were not stored once");
    const auto restored = chart::readCache(path);
    expect(restored.tiles.size() == 1 && restored.tiles.front().vertices.size() == vertices.size() &&
           std::memcmp(restored.tiles.front().vertices.data(), vertices.data(),
                       vertices.size() * sizeof(chart::Vertex)) == 0,
           "Shared vertices did not restore exactly");
    expect(restored.tiles.front().reliefRanges.size() == 1 &&
           restored.tiles.front().reliefRanges.front().vertexCount == 240000, "Relief ranges changed");
}

// Caches from earlier releases are still read after an upgrade.
void testLegacyCache(const fs::path& path) {
    std::vector<std::uint8_t> bytes;
    const auto put = [&](const void* data, std::size_t size) {
        const auto* begin = static_cast<const std::uint8_t*>(data);
        bytes.insert(bytes.end(), begin, begin + size);
    };
    const chart::Bounds bounds{10, 20, 14, 24};
    const std::array<chart::Vertex, 3> vertices{{{0, 0, 0, 0, chart::color(9, 8, 7)},
                                                 {4, 0, 0, 0, chart::color(9, 8, 7)},
                                                 {0, 4, 0, 0, chart::color(9, 8, 7)}}};
    put("ENCMESH4", 8);
    const std::array<std::uint32_t, 4> header{30000, 4, 6, 1};
    put(&bounds, sizeof(bounds));
    put(header.data(), sizeof(header));
    put("US4OLDER", 6);
    const chart::Point origin{10, 20};
    put(&origin, sizeof(origin));
    put(&bounds, sizeof(bounds));
    const std::uint64_t count = vertices.size();
    put(&count, sizeof(count));
    const std::uint32_t order = 2;
    const float cutoff = 0;
    put(&order, sizeof(order));
    put(&cutoff, sizeof(cutoff));
    put(vertices.data(), sizeof(vertices));
    const std::array<std::uint32_t, 4> ranges{1, 0, 0, 3};
    put(ranges.data(), sizeof(ranges));
    chart::Xxh64 checksum;
    checksum.add(bytes.data(), bytes.size());
    const auto trailer = checksum.value();
    put(&trailer, sizeof(trailer));
    std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()),
                                                 static_cast<std::streamsize>(bytes.size()));
    const auto restored = chart::readCache(path);
    expect(restored.name == "US4OLD" && restored.compilationScale == 30000 && restored.tiles.size() == 1 &&
           restored.tiles.front().vertices.size() == 3 && restored.tiles.front().vertices[1].x == 4 &&
           restored.tiles.front().reliefRanges.size() == 1, "An ENCMESH4 cache no longer reads");
}

} // namespace

void testNoaaRasterPadding() {
    // A 1280 by 800 pixel view at 10 m per pixel off Boston.
    const chart::Bounds visible{-7911400.0, 5209000.0, -7898600.0, 5217000.0};
    const auto padded = chart::padNoaaRaster(visible, 1280, 800);
    expect(chart::noaaRasterCovers(padded, visible, 1280, 800), "Padded NOAA image does not cover its view");
    expect(close((padded.bounds.east - padded.bounds.west) / padded.width, 10.0) &&
               close((padded.bounds.north - padded.bounds.south) / padded.height, 10.0),
           "Padded NOAA image changed the portrayal scale");
    expect(padded.width >= 1280 + 2 * 320 && padded.height >= 800 + 2 * 200 &&
               padded.width % 128 == 0 && padded.height % 128 == 0,
           "NOAA image padding is not a quarter view on each side on the pixel grid");
    expect(static_cast<std::uint64_t>(padded.width) * padded.height <= chart::maxNoaaRasterPixels,
           "Padded NOAA image exceeds the pixel limit");

    // A small pan stays within the image and snaps to the same request.
    const chart::Bounds panned{visible.west + 900.0, visible.south - 400.0, visible.east + 900.0,
                               visible.north - 400.0};
    expect(chart::noaaRasterCovers(padded, panned, 1280, 800), "Small pan left the padded NOAA image");
    const auto again = chart::padNoaaRaster({visible.west + 30.0, visible.south, visible.east + 30.0,
                                             visible.north}, 1280, 800);
    expect(again.width == padded.width && again.height == padded.height &&
               again.bounds.west == padded.bounds.west && again.bounds.north == padded.bounds.north,
           "Nearby views do not share the snapped NOAA request");

    // A pan past the padding, or a zoom, needs another image.
    const chart::Bounds far{visible.west + 6000.0, visible.south, visible.east + 6000.0, visible.north};
    expect(!chart::noaaRasterCovers(padded, far, 1280, 800), "Distant pan reused the NOAA image");
    const chart::Bounds zoomed{visible.west + 100.0, visible.south + 100.0, visible.east - 100.0,
                               visible.north - 100.0};
    expect(!chart::noaaRasterCovers(padded, zoomed, 1280, 800), "Zoomed view reused the NOAA image");

    // Without room in the limits the view is requested exactly.
    const chart::Bounds wide{-7930000.0, 5200000.0, -7930000.0 + 3840.0 * 4, 5200000.0 + 2160.0 * 4};
    const auto full = chart::padNoaaRaster(wide, 3840, 2160);
    expect(full.width == 3840 && full.height == 2160 && full.bounds.west == wide.west,
           "NOAA image padding exceeded the size limits");
}

void touch(const fs::path& path, std::chrono::hours age) {
    fs::create_directories(path.parent_path());
    if (!fs::exists(path)) std::ofstream(path) << "entry\n";
    fs::last_write_time(path, fs::file_time_type::clock::now() - age);
}

void testCachePruning(const fs::path& root) {
    using std::chrono::hours;
    const auto day = hours(24);
    const auto meshes = root / "meshes" / "s57-catalogue-3-test";
    const auto edition = [&](char digit) {
        return meshes / ("noaa-US5TEST-" + std::string(64, digit) + ".mesh");
    };
    touch(edition('a'), 3 * day);
    touch(edition('b'), hours(1));
    touch(meshes / "cell-used.mesh", hours(1));
    touch(meshes / "cell-unused.mesh", 10 * day);
    touch(meshes / "archive-unused" / "1.mesh", 10 * day);
    touch(meshes / "archive-unused" / "count", 10 * day);
    fs::last_write_time(meshes / "archive-unused", fs::file_time_type::clock::now() - 10 * day);
    touch(meshes / ".staging-old" / "ready" / "1.mesh", 2 * day);
    fs::last_write_time(meshes / ".staging-old", fs::file_time_type::clock::now() - 2 * day);
    touch(meshes / ".staging-new" / "ready" / "1.mesh", hours(0));
    touch(meshes / "noaa-US5TEST-" "lock-target.mesh.lock", hours(0));
    touch(root / "noaa" / "US5TEST.zip", 400 * day);
    touch(root / "noaa" / "US5TEST.zip.lock", 400 * day);
    touch(root / "noaa" / "US5GONE.zip.lock", 400 * day);
    touch(root / "portrayal" / "Signed101_PC_2.1.0.zip", 400 * day);
    touch(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba", 400 * day);
    touch(root / "fingerprints" / "unused", 40 * day);
    touch(root / "fingerprints" / "used", hours(1));
    touch(root / "relief-mesh-v1" / "unused.mesh", 40 * day);
    touch(root / "relief-mesh-v1" / ".tile.mesh.partial-1-2", 3 * day);
    touch(root / "relief-enc-v6" / "unused" / "observations", 40 * day);
    fs::last_write_time(root / "relief-enc-v6" / "unused", fs::file_time_type::clock::now() - 40 * day);
    touch(root / ".chart-cache-abcdef", 2 * day);

    expect(chart::current_portrayal_cache_file("Signed101_PC_2.1.0.zip"),
           "The portrayal catalogue download was not recognised as current");
    expect(!chart::current_portrayal_cache_file("s101-0.0.0-atlas-v1-day.rgba"),
           "An earlier portrayal atlas was recognised as current");

    // With fewer than 30 days of use recorded, only superseded and leftover entries go.
    const auto now = std::chrono::system_clock::now();
    const auto first = chart::pruneCache(root, now);
    expect(!fs::exists(edition('a')) && fs::exists(edition('b')), "A replaced NOAA edition's mesh was kept");
    expect(!fs::exists(meshes / ".staging-old") && fs::exists(meshes / ".staging-new"),
           "Staging leftovers were not pruned by age");
    expect(!fs::exists(root / ".chart-cache-abcdef") &&
               !fs::exists(root / "relief-mesh-v1" / ".tile.mesh.partial-1-2"),
           "Staged cache files were left behind");
    expect(!fs::exists(root / "noaa" / "US5GONE.zip.lock") && fs::exists(root / "noaa" / "US5TEST.zip.lock") &&
               !fs::exists(meshes / "noaa-US5TEST-lock-target.mesh.lock"),
           "Orphaned lock files were not pruned");
    expect(fs::exists(meshes / "cell-unused.mesh") && fs::exists(root / "fingerprints" / "unused") &&
               fs::exists(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba"),
           "Entries were pruned before 30 days of use were recorded");
    expect(first.entries == 6 && first.bytes > 0, "Pruning reported the wrong number of entries");
    expect(!chart::pruneCacheOncePerDay(root), "The cache was pruned twice on the same day");

    // Thirty days of use that never needed an entry make it unused.
    for (int offset = 1; offset < 30; ++offset) {
        chart::pruneCache(root, now + offset * day);
        expect(fs::exists(meshes / "cell-unused.mesh") == (offset < 29),
               "Entry pruning did not wait for 30 days of use");
    }
    expect(fs::exists(meshes / "cell-used.mesh") && fs::exists(edition('b')) &&
               fs::exists(root / "fingerprints" / "used"),
           "Entries used within the last 30 days of use were pruned");
    expect(!fs::exists(meshes / "archive-unused") && !fs::exists(root / "fingerprints" / "unused") &&
               !fs::exists(root / "relief-mesh-v1" / "unused.mesh") && !fs::exists(root / "relief-enc-v6" / "unused") &&
               !fs::exists(root / "portrayal" / "s101-0.0.0-atlas-v1-day.rgba"),
           "Unused cache entries were not pruned");
    expect(fs::exists(root / "noaa" / "US5TEST.zip") && fs::exists(root / "portrayal" / "Signed101_PC_2.1.0.zip"),
           "Downloads were pruned");
    std::ifstream activity(root / ".cache-activity");
    std::size_t days = 0;
    for (std::string line; std::getline(activity, line);) ++days;
    expect(days == 30, "The cache activity list does not hold the last 30 days of use");
}

int main() {
    std::string temp = (fs::temp_directory_path() / "chart-tests-XXXXXX").string();
    if (::mkdtemp(temp.data()) == nullptr) {
        return 1;
    }
    int result = 0;
    try {
        testNavigation();
        testOrientation();
        testNoaaRasterPadding();
        testNoaaSession(fs::path(temp) / "session");
        fs::create_directory(fs::path(temp) / "cache");
        testCache(fs::path(temp) / "cache" / "cache.mesh");
        testCompactCache(fs::path(temp) / "compact.mesh");
        testLegacyCache(fs::path(temp) / "legacy.mesh");
        testNoaaArea(fs::path(temp));
        testNoaaPrefetch(fs::path(temp) / "prefetch");
        testOfflineCoverage(fs::path(temp) / "offline");
        testCachePruning(fs::path(temp) / "pruning");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    fs::remove_all(temp);
    return result;
}
