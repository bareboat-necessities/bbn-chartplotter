/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/overlay_scene.hpp"
#include "render/screen_overlay.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <numbers>
#include <set>
#include <stdexcept>
#include <utility>

namespace {

using namespace chart;

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

bool close(double left, double right, double tolerance = 1e-6) {
    return std::abs(left - right) <= tolerance;
}

std::uint8_t alpha(const OverlayImage& image, int x, int y) {
    if (x < 0 || y < 0 || x >= static_cast<int>(image.width) || y >= static_cast<int>(image.height)) return 0;
    return image.rgba[(static_cast<std::size_t>(y) * image.width + x) * 4 + 3];
}

void checkRaster(const ScreenOverlayRaster& raster, Point scale) {
    expect(raster.image && raster.bounds.valid(), "Screen coverage image is missing");
    const auto& image = *raster.image;
    expect(image.width > 0 && image.height > 0 &&
           image.rgba.size() == static_cast<std::size_t>(image.width) * image.height * 4,
           "Screen coverage image has an invalid extent");
    expect(close(raster.bounds.west * scale.x, std::round(raster.bounds.west * scale.x)) &&
           close(raster.bounds.south * scale.y, std::round(raster.bounds.south * scale.y)),
           "Screen image origin falls between physical pixels");
    expect(close((raster.bounds.east - raster.bounds.west) * scale.x, image.width) &&
           close((raster.bounds.north - raster.bounds.south) * scale.y, image.height),
           "Screen image is stretched instead of mapping one texel to one physical pixel");
    for (std::size_t pixel = 0; pixel < image.rgba.size(); pixel += 4) {
        if (image.rgba[pixel + 3] == 0) continue;
        expect(image.rgba[pixel] == 255 && image.rgba[pixel + 1] == 255 && image.rgba[pixel + 2] == 255,
               "Coverage mask contains premultiplied or tinted RGB");
    }
}

void fontCoverage() {
    const OverlayAnnotation note{{37.3, 49.7}, "NOAA ENC: café, Agyp 15 m — keep clear.", true, 350};
    std::array<unsigned, 3> heights{};
    std::size_t index{};
    for (const auto scale : {Point{1, 1}, Point{2, 2}, Point{1.25, 1.5}}) {
        const auto raster = rasterizeScreenText(note, 15, scale, nullptr, Priority::visibleChart);
        checkRaster(raster, scale);
        heights[index++] = raster.image->height;
        std::set<std::uint8_t> levels;
        for (std::size_t pixel = 3; pixel < raster.image->rgba.size(); pixel += 4) {
            levels.insert(raster.image->rgba[pixel]);
        }
        expect(levels.size() > 16, "Font coverage was quantized back to a few opacity levels");
        expect(raster.bounds.east - raster.bounds.west <= note.maxWidthPixels + 4 / scale.x,
               "Font escaped its requested panel width");
        expect(std::abs(raster.bounds.west - note.position.x) <= 3 / scale.x,
               "Left-aligned text moved away from its requested anchor");
    }
    expect(heights[1] > heights[0] * 1.6 && heights[1] < heights[0] * 2.4,
           "HiDPI font reused the low-resolution bitmap");
    expect(heights[2] > heights[0], "Fractional display scale did not increase font raster resolution");

    const auto bounded = rasterizeScreenText({{60, 80}, std::string(100, 'W'), true, 180},
                                             15, {2, 2}, nullptr, Priority::visibleChart);
    checkRaster(bounded, {2, 2});
    expect(bounded.bounds.east - bounded.bounds.west <= 182,
           "A wide line overran the details panel after rasterization");
    auto heading = note;
    heading.style = OverlayAnnotation::Style::bold;
    const auto bold = rasterizeScreenText(heading, 15, {1, 1}, nullptr, Priority::visibleChart);
    checkRaster(bold, {1, 1});
    const auto plain = rasterizeScreenText(note, 15, {1, 1}, nullptr, Priority::visibleChart);
    expect(bold.image->rgba != plain.image->rgba, "Bold headings reused the plain text mask");

    const auto empty = rasterizeScreenText({{20, 20}, "", true, 100}, 15, {1, 1},
                                           nullptr, Priority::visibleChart);
    expect(!empty.image, "Empty text allocated a visible screen image");
}

void openBridgeIcons() {
    for (const char* name : {"sensor-gps-bad", "sensor-gps-full", "sensor-gps-medium", "sensor-gps-low",
                             "satellite-off", "time", "heading-n-up-proposal", "heading-c-up-proposal",
                             "heading-h-up-proposal", "rotate", "location-generic", "search", "warning-google",
                             "alarm-pob"}) {
        for (double dpi : {1., 2.}) {
            const auto raster = rasterizeScreenText({{40,40}, name, false, 0, OverlayAnnotation::Style::openBridge},
                                                    24, {dpi,dpi}, nullptr, Priority::visibleChart);
            expect(raster.image && raster.image->width == 24 * dpi, "Missing OpenBridge icon");
            const auto& pixels = raster.image->rgba;
            bool clear = false, solid = false;
            for (std::size_t i = 3; i < pixels.size(); i += 4) {
                clear |= pixels[i] == 0;
                solid |= pixels[i] > 200;
            }
            expect(clear && solid, "OpenBridge mask is blank or opaque");
        }
    }
}

void embossedUnits() {
    for (double dpi : {1., 1.5, 2.}) {
        const auto raster = rasterizeScreenText({{100, 36}, "FATHOMS", false, 186, OverlayAnnotation::Style::embossed},
                                                36, {dpi, dpi}, nullptr, Priority::visibleChart);
        expect(raster.image && raster.bounds.east - raster.bounds.west <= 188, "Units exceed panel width");
        const auto& pixels = raster.image->rgba;
        bool light = false, dark = false, face = false;
        for (std::size_t i = 0; i < pixels.size(); i += 4) {
            expect(pixels[i+3] < 255, "Opaque unit lettering");
            if (!pixels[i+3]) continue;
            light |= pixels[i] > 220;
            dark |= pixels[i] < 50;
            face |= pixels[i] == 144 && pixels[i+3] == 88;
        }
        expect(light && dark && face, "Missing unit bevel or translucent face");
    }
}

void inspectionLanguages() {
    for (const auto scale : {Point{1, 1}, Point{1.25, 1.5}, Point{2, 2}}) {
        const auto render = [&](std::string text) {
            auto raster = rasterizeScreenText({{12, 40}, std::move(text), true, 340},
                                              15, scale, nullptr, Priority::visibleChart);
            checkRaster(raster, scale);
            expect(raster.missingGlyphs == 0, "Inspection text needs a font covering East Asian scripts");
            expect(raster.bounds.east - raster.bounds.west <= 340 + 4 / scale.x,
                   "Mixed-script inspection text exceeds the panel width");
            return raster.image;
        };
        render("name:ja = 横浜港（よこはまこう）\nname:ko = 부산항\nname:zh = 上海港 / 臺灣");
        for (const auto& pair : {std::pair{"あ", "い"}, std::pair{"부", "산"}, std::pair{"港", "海"}}) {
            expect(render(pair.first)->rgba != render(pair.second)->rgba,
                   "Different inspection characters produced identical glyph masks");
        }
    }
}

OverlayScreenPath ring() {
    OverlayScreenPath result{{}, true};
    for (int point = 0; point < 32; ++point) {
        const auto angle = point * 2 * std::numbers::pi / 32;
        result.points.push_back({100 + 13 * std::cos(angle), 100 + 13 * std::sin(angle)});
    }
    return result;
}

void strokeCoverage() {
    for (const auto scale : {Point{1, 1}, Point{2, 2}, Point{1.25, 1.5}}) {
        const auto raster = rasterizeScreenStroke(ring(), 2, scale, nullptr, Priority::visibleChart);
        checkRaster(raster, scale);
        const auto& image = *raster.image;
        unsigned partial{};
        double coverage{}, difference{};
        const auto centerX = (100 - raster.bounds.west) * scale.x;
        const auto centerY = (100 - raster.bounds.south) * scale.y;
        for (int y = 0; y < static_cast<int>(image.height); ++y) {
            for (int x = 0; x < static_cast<int>(image.width); ++x) {
                const auto a = alpha(image, x, y);
                partial += a != 0 && a != 255;
                coverage += a;
                // The chosen scales leave the ring center on an integral
                // framebuffer coordinate, so opposite pixel centers pair up.
                const auto oppositeX = static_cast<int>(std::lround(2 * centerX - 1 - x));
                const auto oppositeY = static_cast<int>(std::lround(2 * centerY - 1 - y));
                difference += std::abs(static_cast<int>(a) - alpha(image, oppositeX, oppositeY));
            }
        }
        expect(partial >= 16, "Crosshair ring has hard edges without coverage antialiasing");
        expect(coverage > 0 && difference < coverage * .08,
               "Joined crosshair stroke has asymmetrical gaps or corners");

        // At the middle of a straight arm, only the two edge rows may have
        // partial coverage. A scaled low-resolution mask broadens this fringe.
        const OverlayScreenPath arm{{{80, 100.25}, {120, 100.25}}, false};
        const auto line = rasterizeScreenStroke(arm, 2, scale, nullptr, Priority::visibleChart);
        checkRaster(line, scale);
        const auto column = static_cast<int>(std::floor((100 - line.bounds.west) * scale.x));
        unsigned partialRows{}, nonzeroRows{};
        for (int row = 0; row < static_cast<int>(line.image->height); ++row) {
            const auto value = alpha(*line.image, column, row);
            partialRows += value != 0 && value != 255;
            nonzeroRows += value != 0;
        }
        expect(partialRows > 0 && partialRows <= 2,
               "Stroke antialiasing spread across more than one physical pixel per edge");
        expect(nonzeroRows >= std::floor(2 * scale.y) && nonzeroRows <= std::ceil(2 * scale.y) + 1,
               "Stroke changed its logical thickness at another display density");
    }
}

void roundedBoxes() {
    const Point size{800, 600};
    const View view{{0, 0}, 1, 0, 0};
    const OverlayScreenPath box{{{100, 100}, {220, 100}, {220, 148}, {100, 148}}, true, 6};
    const OverlayStyle style{color(255, 204, 86), color(20, 92, 67), 1};
    OverlayScene scene;
    expect(scene.apply({{{1, box, style, {.pickable = false}}}, {}}).rejected.empty(), "Rounded box was rejected");
    for (const auto scale : {Point{1, 1}, Point{2, 2}, Point{1.25, 1.5}}) {
        const auto before = scene.rebuiltMeshes();
        const ChartCoordinates coordinates(view, size, {size.x * scale.x, size.y * scale.y});
        scene.project(coordinates, view, size, {}, 0);
        expect(scene.rebuiltMeshes() == before + 1, "Rounded box kept the edge width of another display density");
        expect(scene.draws().size() == 1 && !scene.draws()[0].image, "Rounded box allocated a texture");
        const auto& draw = scene.draws()[0];
        // Half a pixel of fade and half a pixel of alignment to the pixel grid.
        expect(std::abs(draw.bounds.west - 100) <= 1.01 / scale.x && std::abs(draw.bounds.east - 220) <= 1.01 / scale.x &&
               std::abs(draw.bounds.south - 100) <= 1.01 / scale.y && std::abs(draw.bounds.north - 148) <= 1.01 / scale.y,
               "Rounded box border left its rectangle");
        scene.project(coordinates, view, size, {}, 0);
        expect(scene.rebuiltMeshes() == before + 1, "Unchanged rounded box was rebuilt");
    }
    auto open = box, skewed = box, triangle = box, negative = box, infinite = box, mark = box;
    open.closed = false;
    skewed.points[0].x += 5;
    triangle.points.pop_back();
    negative.cornerRadius = -1;
    infinite.cornerRadius = std::numeric_limits<double>::infinity();
    mark.cornerMark = -1;
    OverlayId id = 10;
    for (const auto& path : {open, skewed, triangle, negative, infinite, mark}) {
        bool rejected{};
        try {
            scene.apply({{{id++, path, style, {}}}, {}});
        } catch (const std::invalid_argument&) { rejected = true; }
        expect(rejected, "Invalid rounded box was accepted");
    }
}

// A rock inside a range ring or beside a course line must stay on the chart.
void outlinesClaimNothing() {
    const Point size{800, 600};
    const View view{{0, 0}, 1, 0, 0};
    const auto center = toGeographic({0, 0});
    const OverlayStyle line{.stroke = color(30, 85, 194)}, filled{.stroke = color(30, 85, 194), .fill = color(30, 85, 194)};
    const auto corner = [](double x, double y) { return toGeographic({x, y}); };
    const std::vector<std::vector<GeoPoint>> square{{corner(-90, -90), corner(90, -90), corner(90, 90), corner(-90, 90)}};
    const auto claimed = [&](OverlayGeometry shape, OverlayStyle style, OverlayPolicy policy) {
        OverlayScene scene;
        scene.apply({{{1, std::move(shape), style, policy}}, {}});
        scene.project(ChartCoordinates(view, size, size), view, size, {}, 0);
        expect(scene.draws().size() == 1, "The overlay was not drawn");
        return scene.reservations().size();
    };
    const OverlayPolicy critical{.pickable = false, .safetyCritical = true};
    const OverlayPolyline course{{corner(0, 0), corner(200, 180)}};
    for (const auto collision : {OverlayCollision::ignore, OverlayCollision::avoid}) {
        auto policy = critical;
        policy.collision = collision;
        expect(claimed(OverlayCircle{center, 200}, line, policy) == 0 && claimed(course, line, policy) == 0 &&
                   claimed(OverlayPolygon{square}, line, policy) == 0 &&
                   claimed(OverlayPaths{{course.points}}, line, policy) == 0,
               "An outline claimed the space that it surrounds");
    }
    expect(claimed(OverlaySymbol{center, 20}, filled, critical) == 1 &&
               claimed(OverlayCircle{center, 200}, filled, critical) == 1 &&
               claimed(OverlayPolygon{square}, filled, critical) == 1,
           "A safety-critical object must claim the space that it covers");
    expect(claimed(course, line, {.collision = OverlayCollision::reserve}) == 1, "An explicit reservation was ignored");

    // It is not dropped either, where something else holds the space.
    OverlayScene scene;
    auto yielding = critical;
    yielding.collision = OverlayCollision::avoid;
    scene.apply({{{1, OverlaySymbol{center, 20}, filled, critical}, {2, OverlayCircle{center, 200}, line, yielding}}, {}});
    scene.project(ChartCoordinates(view, size, size), view, size, {}, 0);
    expect(scene.draws().size() == 2, "A safety-critical outline gave way to another overlay");
}

void shapeCoverage() {
    const OverlayScreenPath box{{{10, 10}, {40, 10}, {40, 30}, {10, 30}}, true};
    expect(needsShapeCoverage(ring()) && !needsShapeCoverage(box), "Only slanted fills need a coverage image");
    constexpr auto fill = color(10, 30, 48, 243);
    constexpr auto rim = color(119, 154, 171);
    const auto texel = [](const OverlayImage& image, int x, int y) {
        const auto* p = image.rgba.data() + (static_cast<std::size_t>(y) * image.width + x) * 4;
        return color(p[0], p[1], p[2], p[3]);
    };
    for (const auto scale : {Point{1, 1}, Point{2, 2}, Point{1.25, 1.5}}) {
        for (const double width : {0., 2.}) {
            const auto raster = rasterizeScreenShape(ring(), {rim, fill, width}, scale, nullptr, Priority::visibleChart);
            const auto& image = *raster.image;
            expect(close((raster.bounds.east - raster.bounds.west) * scale.x, image.width) &&
                   close((raster.bounds.north - raster.bounds.south) * scale.y, image.height),
                   "Filled shape is stretched instead of mapping one texel to one physical pixel");
            const auto x = static_cast<int>((100 - raster.bounds.west) * scale.x);
            const auto y = static_cast<int>((100 - raster.bounds.south) * scale.y);
            expect(texel(image, x, y) == fill, "Filled shape changed its interior color or opacity");
            std::set<std::uint8_t> levels;
            bool outlined{};
            for (int row = 0; row < static_cast<int>(image.height); ++row) {
                for (int column = 0; column < static_cast<int>(image.width); ++column) {
                    levels.insert(alpha(image, column, row));
                    outlined |= texel(image, column, row) == rim;
                }
            }
            expect(levels.size() > 16, "Filled disc has hard edges without coverage antialiasing");
            expect(outlined == (width > 0), "Filled shape has the wrong outline");
        }
    }

    auto large = ring();
    for (auto& point : large.points) point = {point.x * 40, point.y * 40};
    const OverlayPolicy policy{.pickable = false, .zOrder = 100};
    const Point size{800, 600};
    const View view{{0, 0}, 1, 0, 0};
    OverlayScene scene;
    scene.apply({{{1, ring(), {rim, fill, 2}, policy}, {2, box, {rim, fill, 2}, policy},
                  {3, large, {rim, fill, 2}, policy}}, {}});
    for (const double dpi : {1., 2.}) {
        scene.project(ChartCoordinates(view, size, {size.x * dpi, size.y * dpi}), view, size, {}, 0);
        for (const auto& draw : scene.draws()) {
            expect(bool(draw.image) == (draw.id == 1), "Filled shape used the wrong drawing path");
            if (draw.image) expect(draw.vertexCount == 6 && close(draw.image->width / dpi, 30, 1.1),
                                   "Filled shape was not rasterized for the display density");
        }
    }
    expect(scene.resourceLimited().empty(), "An oversized filled shape was not drawn as triangles");
}

void geographicText() {
    const Point size{800, 600};
    const View view{{0, 0}, 1, 0, 0};
    const auto label = [](Point at, std::string text, double fontSize = 12) {
        return OverlayBatch{{{1, OverlayText{toGeographic(at), std::move(text), {0, -20}},
                              {.stroke = color(1, 2, 3), .sizePixels = fontSize}, {}}}, {}};
    };
    for (const double dpi : {1., 1.5, 2.}) {
        OverlayScene scene;
        const auto draw = [&](View camera) {
            scene.project(ChartCoordinates(camera, size, {size.x * dpi, size.y * dpi}), camera, size, {}, 0);
            expect(scene.draws().size() == 1 && scene.draws()[0].image && scene.draws()[0].coverageMask,
                   "A geographic label has no coverage image");
            const auto result = scene.draws()[0];
            for (const auto edge : {result.bounds.west, result.bounds.south, result.bounds.east, result.bounds.north})
                expect(close(edge * dpi, std::round(edge * dpi), 1e-6), "A geographic label lies between two pixels");
            expect(close((result.bounds.east - result.bounds.west) * dpi, result.image->width, 1e-6),
                   "A geographic label is stretched");
            return result;
        };
        scene.apply(label({10.3, 20.6}, "SALISH EXPRESS"));
        const auto first = draw(view);
        expect(close(first.bounds.center().x, 410.3, 1.5) && close(first.bounds.center().y, 259.4, 1.5),
               "A geographic label is in the wrong place");
        std::set<std::uint8_t> levels;
        for (std::size_t i = 3; i < first.image->rgba.size(); i += 4) levels.insert(first.image->rgba[i]);
        expect(levels.size() > 16, "A geographic label has hard edges");

        scene.apply(label({17.9, 24.2}, "SALISH EXPRESS"));
        expect(draw(view).image == first.image, "A label that moves must keep its image");
        expect(draw({{3.7, 1.2}, 1, 0, 0}).image == first.image, "A label must keep its image as the chart moves");
        expect(scene.images().contains(first.image.get()), "The image of a label must stay resident");
        scene.apply(label({17.9, 24.2}, "WINDSONG"));
        expect(draw(view).image != first.image, "Another name needs another image");
        const auto name = draw(view).image;
        scene.apply(label({17.9, 24.2}, "WINDSONG", 18));
        expect(draw(view).image->height > name->height, "A larger label needs a larger image");
        scene.apply(label({17.9, 24.2}, ""));
        scene.project(ChartCoordinates(view, size, size), view, size, {}, 0);
        expect(scene.draws().empty() && scene.resourceLimited().empty(), "An empty label must not be drawn");
    }
}

void rasterBudgets() {
    ResourceManager resources({.cpuBytes = 4U << 20, .temporaryBytes = 1U << 20});
    {
        const auto raster = rasterizeScreenText({{20, 20}, "Bounded coverage memory", true, 350},
                                                15, {2, 2}, &resources, Priority::visibleChart);
        const auto snapshot = resources.snapshot();
        expect(raster.image && raster.charge.bytes() >= raster.image->rgba.size(),
               "Retained text pixels have no managed memory charge");
        expect(snapshot.cpuBytes >= raster.image->rgba.size() && snapshot.temporaryBytes == 0 &&
               snapshot.peakTemporaryBytes > 0, "Cairo text working memory was not admitted and released");
    }
    expect(resources.snapshot().cpuBytes == 0, "Text raster charge survived its allocation");
    {
        const auto raster = rasterizeScreenStroke(ring(), 5, {2, 2}, &resources, Priority::visibleChart);
        const auto snapshot = resources.snapshot();
        expect(raster.image && raster.charge.bytes() >= raster.image->rgba.size() && snapshot.temporaryBytes == 0,
               "Crosshair pixels or temporary raster memory escaped accounting");
    }
    expect(resources.snapshot().cpuBytes == 0, "Stroke raster charge survived its allocation");

    ResourceManager limited({.cpuBytes = 128, .temporaryBytes = 64});
    bool deniedText{}, deniedStroke{};
    try {
        static_cast<void>(rasterizeScreenText({{0, 0}, "Too much for this budget", true, 350},
                                             15, {2, 2}, &limited, Priority::visibleChart));
    } catch (const ResourcePressure&) { deniedText = true; }
    try {
        static_cast<void>(rasterizeScreenStroke(ring(), 5, {2, 2}, &limited, Priority::visibleChart));
    } catch (const ResourcePressure&) { deniedStroke = true; }
    expect(deniedText && deniedStroke && limited.snapshot().cpuBytes == 0,
           "Screen raster exceeded its budget or retained a failed allocation");
}

void sceneCaching() {
    const auto resources = std::make_shared<ResourceManager>();
    OverlayScene scene(resources);
    const Point size{800, 600};
    const View view{{100, 200}, 20, 0, 0};
    const OverlayPolicy policy{.pickable = false, .zOrder = 100};
    auto label = DynamicOverlay{1, OverlayAnnotation{{20, 40}, "NOAA object details", true, 300},
                                {color(255, 255, 255), 0, 1, 15}, policy};
    const DynamicOverlay cursor{2, ring(), {color(255, 255, 220), 0, 2}, policy};
    expect(scene.apply({{label, cursor}, {}}).rejected.empty(), "Small screen UI was rejected");
    scene.project(ChartCoordinates(view, size, size), view, size, {}, 0);
    expect(scene.draws().size() == 2, "Screen UI was missing after projection");
    std::array<std::weak_ptr<const OverlayImage>, 2> original;
    for (std::size_t i = 0; i < scene.draws().size(); ++i) {
        const auto& draw = scene.draws()[i];
        expect(draw.image && draw.vertexCount == 6, "Screen image became a per-pixel triangle mesh");
        original[i] = draw.image;
    }
    scene.present();
    const auto before = scene.rebuiltMeshes();
    const View moved{{300000, 900000}, 350, 125, 76};
    scene.project(ChartCoordinates(moved, size, size), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == before, "Chart movement rerasterized fixed UI");
    for (std::size_t i = 0; i < scene.draws().size(); ++i) {
        expect(original[i].lock() == scene.draws()[i].image, "Chart movement replaced a cached coverage image");
    }

    scene.project(ChartCoordinates(moved, size, {1600, 1200}), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == before + 2, "DPI-only change did not rerasterize the fixed UI");
    for (std::size_t i = 0; i < scene.draws().size(); ++i) {
        expect(!original[i].expired() && original[i].lock() != scene.draws()[i].image,
               "Presented image lifetime was lost or low-DPI image was reused");
    }
    scene.present();
    expect(original[0].expired() && original[1].expired(), "Retired presentation kept obsolete coverage images");
    const auto highDpi = scene.rebuiltMeshes();
    scene.project(ChartCoordinates(moved, size, {1600, 1200}), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == highDpi, "Unchanged HiDPI UI rerasterized every frame");

    std::get<OverlayAnnotation>(label.geometry).text = "Updated object details";
    scene.apply({{label}, {}});
    scene.project(ChartCoordinates(moved, size, {1600, 1200}), moved, size, {}, 0);
    expect(scene.rebuiltMeshes() == highDpi + 1, "A changed note reused stale pixels or rebuilt the reticle");
    scene.present();
    scene.apply({{}, {1, 2}});
    scene.project(ChartCoordinates(moved, size, {1600, 1200}), moved, size, {}, 0);
    scene.present();
    expect(resources->snapshot().cpuBytes == 0, "Removed screen UI retained its managed raster allocations");
}

void coveragePicking() {
    const Point size{800, 600};
    const View view{{0, 0}, 1, 0, 0};
    for (const auto scale : {Point{1, 1}, Point{2, 2}, Point{1.25, 1.5}}) {
        OverlayScene scene;
        const ChartCoordinates coordinates(view, size, {size.x * scale.x, size.y * scale.y});
        scene.apply({{
            {1, ring(), {color(255, 255, 255), 0, 2}, {}},
            {2, OverlayAnnotation{{200, 100}, "I     I", true, 300}, {color(255, 255, 255), 0, 1, 24}, {}},
            {3, OverlayAnnotation{{400, 100}, "Invisible", true, 200}, {color(255, 255, 255, 0), 0, 1, 24}, {}}
        }, {}});
        scene.project(coordinates, view, size, {}, 0);
        expect(scene.draws().size() == 2, "Transparent screen ink emitted a pickable image quad");
        scene.present();
        expect(scene.pickPresented({100, 100}, 5).empty(), "A ring's empty center became a coverage hit");
        const auto stroke = scene.pickPresented({113, 100}, 0);
        expect(stroke.size() == 1 && stroke[0].id == 1 && stroke[0].distancePixels == 0,
               "A visible stroke texel did not remain pickable");
        expect(scene.pickPresented({115.5, 100}, 1).empty(), "Picking included a transparent stroke gutter");
        const auto nearby = scene.pickPresented({115.5, 100}, 2);
        expect(nearby.size() == 1 && nearby[0].id == 1 && nearby[0].distancePixels > 0 &&
               nearby[0].distancePixels <= 2, "Stroke picking lost its logical distance tolerance");

        const auto label = std::ranges::find(scene.draws(), OverlayId{2}, &OverlayDraw::id);
        expect(label != scene.draws().end() && label->image, "Pickable text mask is missing");
        const auto gap = label->bounds.center();
        expect(scene.pickPresented(gap, 1).empty(), "Whitespace between glyphs became a label hit");
        Point ink;
        bool found{};
        for (std::uint32_t y = 0; y < label->image->height && !found; ++y) {
            for (std::uint32_t x = 0; x < label->image->width; ++x) {
                if (!alpha(*label->image, x, y)) continue;
                ink = {label->bounds.west + (x + .5) / scale.x,
                       label->bounds.south + (y + .5) / scale.y};
                found = true;
                break;
            }
        }
        const auto letter = scene.pickPresented(ink, 0);
        expect(found && letter.size() == 1 && letter[0].id == 2,
               "A visible glyph texel did not remain pickable");

        auto relocated = ring();
        for (auto& point : relocated.points) point.x += 400;
        scene.apply({{{1, std::move(relocated), {color(255, 255, 255), 0, 2}, {}}}, {}});
        scene.project(coordinates, view, size, {}, 0);
        expect(!scene.pickPresented({113, 100}, 0).empty() && scene.pickPresented({513, 100}, 0).empty(),
               "An unpresented mask replaced the image used for picking");
        scene.present();
        expect(scene.pickPresented({113, 100}, 0).empty() && !scene.pickPresented({513, 100}, 0).empty(),
               "The presented mask kept obsolete picking coordinates");
        expect(scene.pickPresented({400, 100}, 20).empty(), "Transparent text remained pickable");

        // Ordinary OverlayRaster keeps its established geographic-quad pick
        // semantics; only generated stroke/text masks use covered texels.
        auto image = std::make_shared<OverlayImage>(OverlayImage{2, 2, std::vector<std::uint8_t>(16, 0)});
        const OverlayRaster raster{image, {coordinates.geoAtScreen({600, 80}), coordinates.geoAtScreen({650, 80}),
                                           coordinates.geoAtScreen({600, 120}), coordinates.geoAtScreen({650, 120})}};
        scene.apply({{{4, raster, {}, {}}}, {}});
        scene.project(coordinates, view, size, {}, 0);
        scene.present();
        const auto ordinary = scene.pickPresented({625, 100}, 0);
        expect(ordinary.size() == 1 && ordinary[0].id == 4, "Ordinary raster picking changed with screen masks");
    }
}

} // namespace

int main() {
    try {
        fontCoverage();
        embossedUnits();
        openBridgeIcons();
        inspectionLanguages();
        strokeCoverage();
        roundedBoxes();
        outlinesClaimNothing();
        shapeCoverage();
        geographicText();
        rasterBudgets();
        sceneCaching();
        coveragePicking();
        std::cout << "Native-DPI screen text, stroke coverage, memory and cache tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
