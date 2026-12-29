/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "core/graticule.hpp"
#include "render/graticule_scene.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <set>
#include <stdexcept>

namespace {
using namespace chart;

void expect(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

const Bounds frame{10, 10, 790, 560};
const Point window{800, 600};

Graticule layout(View view) { return layoutGraticule(ChartCoordinates(view, window, window), frame); }

void testLabels() {
    using enum GraticuleAxis;
    constexpr auto d = graticuleDegree, m = graticuleMinute;
    expect(graticuleLabel(54 * d, latitude, d) == "54°N" && graticuleLabel(-122 * d, longitude, 5 * d) == "122°W",
           "Whole degrees need no minutes");
    expect(graticuleLabel(54 * d, latitude, 10 * m) == "54°00′N" && graticuleLabel(54 * d + 5 * m, latitude, 5 * m) == "54°05′N",
           "Minutes should have two digits next to labels with minutes");
    expect(graticuleLabel(-(12 * d + 13 * m + 500), latitude, 500) == "12°13.5′S" &&
           graticuleLabel(12 * d + 50, longitude, 50) == "12°00.05′E" && graticuleLabel(7, latitude, 1) == "0°00.007′N",
           "Decimal minutes lost their resolution");
    expect(graticuleLabel(12 * d + 59 * m + 999, latitude, m) == "13°00′N", "Rounding must carry into the degrees");
    expect(graticuleLabel(0, latitude, d) == "0°" && graticuleLabel(180 * d, longitude, d) == "180°" &&
           graticuleLabel(-180 * d, longitude, d) == "180°", "The equator, Greenwich and date line have no hemisphere");
    expect(graticuleLabel(190 * d, longitude, d) == "170°W" && graticuleLabel(-190 * d, longitude, d) == "170°E",
           "Longitudes past the date line should wrap");
}

void testIntervals() {
    std::int64_t previous{};
    for (double length = 100; length > 1e-6; length /= 1.1) {
        const auto step = graticuleInterval(length, 100);
        expect(step.line >= previous && step.line % step.bar == 0 && step.bar % step.tick == 0,
               "Intervals must nest and grow while zooming out");
        expect(step.line * length >= 100 || step.line == 180 * graticuleDegree, "Grid lines are too close together");
        expect(step.tick * length > 1.9 || step.line == 180 * graticuleDegree, "Frame ticks would merge");
        previous = step.line;
    }
    // The bars cover alternate intervals and do not depend on the visible range.
    const GraticuleInterval step{10'000, 2'000, 1'000};
    const auto bars = graticuleBars(-3'000, 5'000, step);
    expect(bars == std::vector<std::pair<double, double>>{{-3'000, -2'000}, {0, 2'000}, {4'000, 5'000}},
           "Scale bars moved with the chart");
    const auto divisions = graticuleDivisions(-1'500, 2'000, step);
    expect(divisions == std::vector<GraticuleDivision>{{-1'000, GraticuleRank::tick}, {0, GraticuleRank::line},
                                                       {1'000, GraticuleRank::tick}, {2'000, GraticuleRank::bar}},
           "Frame divisions have the wrong rank");
}

void testLayout() {
    const auto center = toProjected({12.224, 54.168});
    const auto grid = layout({center, 300, 0, 0});
    expect(!grid.lines.empty(), "The visible area has no grid lines");
    for (const auto& [a, b] : grid.lines) {
        for (const auto p : {a, b}) {
            expect(p.x >= frame.west - 1e-6 && p.x <= frame.east + 1e-6 && p.y >= frame.south - 1e-6 &&
                   p.y <= frame.north + 1e-6, "A grid line left the frame");
        }
        expect(std::abs(a.x - b.x) < 1e-6 || std::abs(a.y - b.y) < 1e-6, "North-up grid lines should follow the axes");
    }
    // Every label names the coordinate at its position.
    const ChartCoordinates coordinates({center, 300, 0, 0}, window, window);
    for (const auto side : {Graticule::top, Graticule::left, Graticule::bottom, Graticule::right}) {
        const auto& scale = grid.sides[side];
        const bool level = side == Graticule::top || side == Graticule::bottom;
        expect(scale.axis == (level ? GraticuleAxis::longitude : GraticuleAxis::latitude) && !scale.bars.empty(),
               "A north-up frame should put longitude on the top and bottom");
        std::size_t labels{};
        for (const auto& division : scale.divisions) {
            const auto geographic = coordinates.geoAtScreen(level ? Point{division.at, frame.south} : Point{frame.west, division.at});
            const auto minutes = (level ? geographic.longitude : geographic.latitude) * 60;
            expect(std::abs(minutes - std::round(minutes)) < 1e-6, "A frame tick missed its whole minute");
            if (division.label.empty()) continue;
            ++labels;
            expect(division.label == graticuleLabel(minutes * graticuleMinute, scale.axis, graticuleMinute) ||
                   std::abs(minutes / 60 - std::round(minutes / 60)) < 1e-6, "A label names another coordinate");
        }
        expect(labels >= 2, "A side of the frame needs at least two labels");
    }

    // Quarter turn: longitude now changes along the left and right sides.
    const auto turned = layout({center, 300, 90, 0});
    expect(turned.sides[Graticule::left].axis == GraticuleAxis::longitude &&
           turned.sides[Graticule::top].axis == GraticuleAxis::latitude, "A rotated frame kept its north-up scales");
    for (const auto& view : {View{center, 300, 33, 0}, View{center, 300, -140, 55}}) {
        const auto slanted = layout(view);
        const ChartCoordinates camera(view, window, window);
        expect(!slanted.lines.empty() && !slanted.sides[Graticule::bottom].divisions.empty(), "A rotated view lost its grid");
        for (const auto& [a, b] : slanted.lines) {
            const auto from = camera.projectedAtScreen(a), to = camera.projectedAtScreen(b);
            expect(std::abs(from.x - to.x) < 0.01 || std::abs(from.y - to.y) < 0.01, "A rotated grid line is not a meridian or parallel");
        }
    }
}

void testWorldLimits() {
    // Across the date line, with a label on either side.
    const auto date = layout({toProjected({180, 0}), 2'000, 0, 0});
    std::set<std::string> labels;
    for (const auto& division : date.sides[Graticule::top].divisions) if (!division.label.empty()) labels.insert(division.label);
    expect(std::ranges::any_of(labels, [](const auto& text) { return text.ends_with('E'); }) &&
           std::ranges::any_of(labels, [](const auto& text) { return text.ends_with('W'); }) && labels.contains("180°"),
           "The date line view did not wrap its longitudes");
    // The projection ends before the poles, inside a view of the whole world.
    const auto world = layout({{0, 0}, worldWidth / 400, 0, 0});
    for (const auto& division : world.sides[Graticule::left].divisions)
        expect(division.at > 100 && division.at < 500, "The latitude scale continued past the Mercator limit");
    expect(layout({{0, worldWidth}, 10, 0, 0}).lines.empty(), "A view beyond the pole has no grid");
    expect(layoutGraticule(ChartCoordinates({{}, 10, 0, 0}, window, window), {5, 5, 5, 40}).lines.empty(),
           "An empty frame has no grid");
    // The closest and widest views stay within a bounded amount of work.
    for (const double scale : {0.05, 1., 100., 10'000., 156'000.}) {
        const auto view = layout({toProjected({-71, 42.3}), scale, 20, 0});
        std::size_t count = view.lines.size();
        for (const auto& side : view.sides) count += side.divisions.size() + side.bars.size();
        expect(count < 3'000, "The grid is too dense");
    }
}

void testScene() {
    GraticuleScene scene;
    const View view{toProjected({12.224, 54.168}), 300, 0, 0};
    expect(!scene.project(view, window, window, {}) && scene.vertices().empty(), "A hidden grid was drawn");
    scene.setStyle(GraticuleStyle{ChartPalette::day, 36});
    expect(scene.project(view, window, window, {}) && !scene.vertices().empty(), "The grid did not appear");
    const auto generation = scene.generation();
    expect(!scene.project(view, window, window, {}) && scene.generation() == generation, "An unchanged view rebuilt the grid");
    const auto image = scene.glyphs().image;
    for (const auto& vertex : scene.vertices())
        expect(vertex.x >= 0 && vertex.x <= window.x && vertex.y >= 0 && vertex.y <= window.y - 36,
               "The frame covers the controls below it");
    const auto text = [&] { return std::ranges::count_if(scene.vertices(), [](const auto& vertex) { return vertex.u >= 0; }); };
    const auto labels = text();
    expect(labels > 0, "The grid has no labels");
    // Whole pixels keep the frame and upright lines sharp.
    expect(std::ranges::all_of(scene.vertices(), [](const auto& vertex) { return vertex.v == 0 || vertex.u >= 0; }),
           "North-up lines need no smoothing");

    auto moved = view;
    moved.center.x += 3'000;
    expect(scene.project(moved, window, window, {}) && scene.glyphs().image == image, "Panning rasterized the labels again");
    const std::array covered{Bounds{0, 0, 800, 60}};
    expect(scene.project(view, window, window, covered) && text() < labels, "Labels ran under a control");
    for (const auto& vertex : scene.vertices())
        expect(vertex.u < 0 || vertex.y >= 55, "A label overlaps its obstacle");
    expect(scene.project(view, window, {1600, 1200}, {}) && scene.glyphs().image != image,
           "A denser display needs sharper labels");
    expect(scene.project({view.center, 300, 30, 0}, window, window, {}) &&
           std::ranges::any_of(scene.vertices(), [](const auto& vertex) { return vertex.u < 0 && vertex.v > 0; }),
           "Slanted lines should be smoothed");

    // Without the frame, the lines and labels take the room of its band.
    const auto edge = [&](auto&& matches) {
        return std::ranges::count_if(scene.vertices(), [&](const auto& vertex) {
            return matches(vertex) && (vertex.x < graticuleBand || vertex.x > window.x - graticuleBand ||
                                       vertex.y < graticuleBand || vertex.y > window.y - 36 - graticuleBand);
        });
    };
    const auto isText = [](const auto& vertex) { return vertex.u >= 0; };
    expect(scene.project(view, window, window, {}) && !edge(isText), "A label covers the scale frame");
    const auto framed = scene.vertices().size();
    scene.setStyle(GraticuleStyle{ChartPalette::day, 36, false});
    expect(scene.project(view, window, window, {}) && scene.vertices().size() < framed, "The scale frame could not be turned off");
    expect(text() > 0 && edge(isText) > 0, "The labels did not move to the edge of the window");
    const auto lines = layoutGraticule(ChartCoordinates(view, window, window), {0, 0, window.x, window.y - 36}).lines.size();
    expect(lines > 0 && scene.vertices().size() - static_cast<std::size_t>(text()) == 6 * lines,
           "A grid without its frame should hold lines and labels only");
    for (const auto& vertex : scene.vertices())
        expect(vertex.u >= 0 || (vertex.x >= 0 && vertex.x <= window.x && vertex.y >= 0 && vertex.y <= window.y - 36),
               "The lines cover the controls below them");
    scene.setStyle(GraticuleStyle{ChartPalette::day, 36});
    expect(scene.project(view, window, window, {}) && scene.vertices().size() == framed, "The scale frame did not return");

    expect(scene.project(view, {90, 60}, {90, 60}, {}) && scene.vertices().empty(), "A tiny window has no room for a frame");
    expect(scene.project(view, window, window, {}), "The grid did not return with the window");
    scene.setStyle({});
    expect(scene.project(view, window, window, {}) && scene.vertices().empty(), "The grid could not be turned off");
}

void testGlyphs() {
    const auto sheet = rasterizeGraticuleGlyphs(11, 1.75);
    const auto alpha = [&](int x, int y) { return sheet.image->rgba[(std::size_t(y) * sheet.image->width + x) * 4 + 3]; };
    expect(sheet.glyphs.size() == 17 && sheet.image->height == 2U * sheet.height, "The label glyph sheet is incomplete");
    for (const auto& [character, glyph] : sheet.glyphs) {
        std::size_t halo{}, ink{};
        for (int y = 0; y < sheet.height; ++y) {
            for (int x = glyph.left; x < glyph.left + glyph.width; ++x) {
                halo += alpha(x, y);
                ink += alpha(x, y + sheet.height);
            }
            expect(!alpha(glyph.left, y) && !alpha(glyph.left + glyph.width - 1, y), "A glyph touches its neighbor");
        }
        expect(ink && halo > ink, "A glyph lacks its halo");
    }
}

} // namespace

int main() {
    try {
        testLabels();
        testIntervals();
        testLayout();
        testWorldLimits();
        testGlyphs();
        testScene();
        std::cout << "Coordinate grid lines, scales, labels and layer passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
