/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_layout.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <limits>
#include <numbers>

int main() {
    using namespace chart;
    const Bounds screen{-100, -100, 100, 100};
    const std::array overlays{Bounds{14, 14, 25, 25}};
    ScreenLayout layout(screen, overlays);
    const Bounds label{-5, -5, 5, 5};
    if (!layout.place(label, false, false, 1, true) ||
        !layout.place(label, false, false, 1) ||
        layout.place(label, false, false, 1) ||
        layout.place(label, false, false, 2) ||
        layout.place(overlays.front()) ||
        !layout.place(overlays.front(), false, true, 3) ||
        !layout.place(label, false, true, 4)) {
        std::cerr << "Optional marks should share space with their own body and avoid siblings. Required marks must remain visible.\n";
        return 1;
    }
    const auto placed = layout.place(label, true, false, 1);
    if (!placed || placed->x != 0 || placed->y <= 0 || placed->y > 24) {
        std::cerr << "Movable labels should be placed clear of previously accepted marks\n";
        return 1;
    }
    const Bounds tallLabel{-12, -15, 12, 15};
    const std::array tallObstacles{Bounds{-12, -39, 12, 39}};
    layout.reset(screen, tallObstacles);
    const auto tallPlaced = layout.place(tallLabel, true);
    if (!tallPlaced || tallPlaced->x != 0 || tallLabel.south + tallPlaced->y <= tallObstacles.front().north ||
        tallLabel.north + tallPlaced->y > screen.north) {
        std::cerr << "Height-based fallback should clear a tall obstacle when compact offsets fail\n";
        return 1;
    }
    // The aid is one pixel clear of the hazard, inside the usual label gap.
    layout.reset(screen, overlays);
    const Bounds hazard{-30, -8, -14, 8};
    const Bounds buoy{-13, -8, 11, 8};
    const Bounds hazardDepth{-26, -5, -10, 5};
    if (!layout.place(hazard, false, false, 1, true) || layout.place(buoy, false, false, 2, true) ||
        !layout.place(buoy, false, false, 2, true, LayoutRole::navigationAid) ||
        layout.place(hazardDepth, false, false, 1) ||
        !layout.place(hazardDepth, false, false, 1, false, LayoutRole::hazardDepth)) {
        std::cerr << "An aid and a neighboring hazard's depth should both remain visible\n";
        return 1;
    }
    if (layout.place(buoy, false, false, 3, true, LayoutRole::navigationAid) || layout.place(buoy, false, false, 4) ||
        !layout.place(buoy, false, true, 3, true, LayoutRole::navigationAid) ||
        layout.place(hazardDepth, false, false, 5, false, LayoutRole::hazardDepth)) {
        std::cerr << "Optional aids should yield to other aids, and labels and other depths should still compete\n";
        return 1;
    }
    layout.reset(screen, overlays);
    const Bounds pile{-60, -8, -44, 8};
    const Bounds besidePile{-50, -8, -30, 8};
    const Bounds deepRock{-20, -8, 4, 8};
    const Bounds shoalRock{-4, -8, 20, 8};
    const Bounds nearbyRock{16, -8, 40, 8};
    const Bounds shoalDepth{-4, -5, 10, 5};
    constexpr auto danger = LayoutRole::hazard;
    constexpr auto readout = LayoutRole::hazardDepth;
    if (!layout.place(pile, false, true, 1, true) || layout.place(besidePile, false, false, 2, true, danger, 2) ||
        !layout.place(deepRock, false, true, 3, true, danger, 4.5F) ||
        layout.place(shoalRock, false, false, 4, true, danger, 4.5F) ||
        layout.place(shoalRock, false, false, 4, true, danger, 6) ||
        !layout.place(shoalRock, false, false, 4, true, danger, 2) || layout.place(shoalDepth, false, false, 5) ||
        !layout.place(shoalDepth, false, false, 4, false, readout) ||
        layout.place(shoalDepth, false, false, 3, false, readout) ||
        !layout.place(nearbyRock, false, false, 6, true, danger, 9) || layout.place(nearbyRock, false, false, 7)) {
        std::cerr << "Only a fixed mark or a hazard at least as shallow may hide a hazard it really covers\n";
        return 1;
    }
    layout.reset(screen);
    // Slight contact at a corner keeps both hazards. Deeper contact, or a required mark inside, hides one.
    if (!layout.place({-60, -9, -36, 9}, false, false, 1, true, danger, 1) ||
        !layout.place({-41, 5, -17, 23}, false, false, 2, true, danger, 1) ||
        layout.place({-44, 3, -20, 21}, false, false, 3, true, danger, 1) ||
        !layout.place({10, -4, 17, 3}, false, true, 4, true) ||
        layout.place({0, -12, 31, 13}, false, false, 5, true, danger, 5)) {
        std::cerr << "Hazards must share a quarter of the smaller width and height before one yields\n";
        return 1;
    }
    const std::array topLabel{Bounds{-12, 49, 12, 79}};
    layout.reset(screen, topLabel);
    const auto topPlaced = layout.place(topLabel.front(), true);
    if (!topPlaced || topLabel.front().north + topPlaced->y >= topLabel.front().south ||
        topLabel.front().south + topPlaced->y < screen.south) {
        std::cerr << "Height-based fallback should try the opposite offset at a screen edge\n";
        return 1;
    }
    layout.reset(screen);
    if (!layout.place(overlays.front()) || !layout.place({95, -5, 105, 5}) ||
        layout.place({101, -5, 105, 5}, false, true)) {
        std::cerr << "Layout reset should release old reservations and retain partially visible marks\n";
        return 1;
    }
    layout.reset(screen);
    const Bounds anchored{-3, -3, 1, 1};
    layout.reserve(anchored, 0);
    if (layout.overlapFraction(anchored, 0) != 0 || layout.overlapFraction(anchored, 1) != 0.5 ||
        layout.overlapFraction({0, -3, 4, 1}, 1) != 0.25 ||
        layout.overlapFraction({1.25, -3, 3, 1}, 1) != 0 || layout.overlapFraction({0, -3, 0, 1}, 1) != 0) {
        std::cerr << "Anchored preflight should ignore its own index and measure and cap exact overlap\n";
        return 1;
    }

    const View view{{4000, 5000}, 2, 90, 60};
    const auto basis = viewBasis(view);
    const Vertex glyph{10, 20, 8, 6, 0, 0, 0, -1};
    const auto projected = annotationPixel(glyph, {3990, 4980}, view, basis);
    if (std::abs(projected.x - 4) > 1e-6 || std::abs(projected.y - 3) > 1e-6) {
        std::cerr << "Screen-sized glyphs should stay upright after applying the view basis\n";
        return 1;
    }
    const auto line = chartOffsets(ChartLayer::contours, true);
    auto close = view;
    close.metersPerPixel = 0.01;
    const auto motif = annotationPixel(glyph, {3990, 4980}, close, basis, line);
    if (std::abs(motif.x - 6) > 1e-6 || std::abs(motif.y + 4) > 1e-6) {
        std::cerr << "Overzoomed line motifs must rotate and foreshorten with the chart\n";
        return 1;
    }
    const Vertex ray{10, 20, 2, 0, 0, -1, 0, -5};
    const auto pen = annotationPixel(ray, {3990, 4980}, close, basis, chartOffsets(ChartLayer::symbols, true));
    if (std::abs(pen.x) > 1e-6 || std::abs(pen.y + 2) > 1e-6) {
        std::cerr << "A light sector pen must follow the chart even when the light symbol stays upright\n";
        return 1;
    }
    // A light ring keeps its size up to 5 m per pixel, then shrinks to 40%.
    const Vertex ring{0, 0, 100, 0, 0, -1, 0.4F, -5};
    const auto radius = [&](double metresPerPixel, ViewBasis axes) {
        const View wide{{4000, 5000}, metresPerPixel};
        const auto p = annotationPixel(ring, {4000, 5000}, wide, axes, ChartOffsets::upright);
        return std::hypot(p.x, p.y);
    };
    const auto north = viewBasis(View{{4000, 5000}, 2});
    if (std::abs(radius(0.1, north) - 100) > 1e-4 || std::abs(radius(5, north) - 100) > 1e-4 ||
        std::abs(radius(8, north) - 62.5) > 1e-4 || std::abs(radius(500, north) - 40) > 1e-4) {
        std::cerr << "A light ring must keep its display size and stay visible on wide views\n";
        return 1;
    }
    // Its sector bearings turn with the chart, even beside upright symbols.
    if (const auto turned = annotationPixel(ring, view.center, view, basis, ChartOffsets::upright);
        std::abs(turned.x) > 1e-4 || std::abs(std::abs(turned.y) - 50) > 1e-4) {
        std::cerr << "A light ring must turn and foreshorten with the chart\n";
        return 1;
    }
    // Wide views shrink rings only where lights crowd each other. Two records
    // of one light do not, and sizes follow the zoom without a jump.
    const std::array crowded{Point{0, 0}, Point{0.1, 0}, Point{1'000, 0}, Point{1'000, 100}, Point{0, 5'000}, Point{20, 5'000}};
    const auto harbour = lightFigureScales(crowded, crowded.size(), 10);
    const auto wide = lightFigureScales(crowded, crowded.size(), 200);
    const auto close20 = lightFigureScales(crowded, crowded.size(), 20);
    const auto pixels = [](float scale) { return scale * lightRingPixels; };
    if (std::ranges::any_of(harbour, [](float scale) { return scale != 1; }) || wide[0] != 1 || wide[1] != 1 ||
        std::abs(pixels(wide[2]) - 30) > 0.01 || wide[3] != wide[2] || std::abs(pixels(wide[4]) - 16) > 0.01 ||
        !(close20[4] > wide[4] && close20[4] < 1)) {
        std::cerr << "Crowded lights must get smaller rings on wide views, and isolated ones keep theirs\n";
        return 1;
    }
    for (const double spacing : {10., 30., 200., 4'000.}) {
        for (double metres = 5; metres < 400; metres *= 1.02) {
            const auto at = [&](double groundMpp) {
                const std::array pair{Point{0, 0}, Point{spacing / groundMpp, 0}};
                return pixels(lightFigureScales(pair, 1, groundMpp).front());
            };
            if (std::abs(at(metres) - at(metres * 1.02)) > 3) {
                std::cerr << "Zooming must not make the ring of a light jump in size\n";
                return 1;
            }
        }
    }
    // The GPU copy of a stroke segment describes its middle, direction and width.
    const auto inner = Vertex{0, 0, 40, 0, 7, -1, 0.45F, -5}, outer = Vertex{0, 0, 42, 0, 7, -1, 0.45F, -5};
    const auto nextInner = Vertex{0, 0, 0, 40, 7, -1, 0.45F, -5}, nextOuter = Vertex{0, 0, 0, 42, 7, -1, 0.45F, -5};
    const auto stroke = figurePen({inner, outer, nextInner, outer, nextOuter, nextInner});
    const auto packed = [&](std::size_t i) { return static_cast<std::uint32_t>(-(*stroke)[i].u - figurePenOffset); };
    if (!stroke || (*stroke)[0].offsetX != 41 || (*stroke)[1].offsetX != 41 || (*stroke)[4].offsetY != 41 ||
        (*stroke)[1].v != 0 || std::abs((*stroke)[4].v - std::numbers::pi_v<float> / 2) > 1e-6F ||
        (packed(0) & figurePenWidthMask) != 64 || (packed(0) & figurePenOuterSide) || !(packed(1) & figurePenOuterSide) ||
        std::abs(static_cast<float>(packed(0) >> 12U) / figurePenScaleUnits - 0.45F) > 1e-3F ||
        std::memcmp(&(*stroke)[1], &(*stroke)[3], sizeof(Vertex)) || std::memcmp(&(*stroke)[2], &(*stroke)[5], sizeof(Vertex)) ||
        figurePen({inner, outer, nextInner, nextInner, outer, nextOuter}) || figurePen({glyph, glyph, glyph, glyph, glyph, glyph})) {
        std::cerr << "A figure stroke must describe its pen, and other triangles must stay unchanged\n";
        return 1;
    }
    const Point origin{3986, 4988};
    const auto anchor = annotationPixel(Vertex{10, 20}, origin, view, basis);
    const auto scaled = annotationPixel(glyph, origin, view, basis, ChartOffsets::standard, 0.5F);
    if (std::abs(scaled.x - anchor.x - 2) > 1e-6 || std::abs(scaled.y - anchor.y - 1.5) > 1e-6) {
        std::cerr << "Shrinking a glyph should scale its offsets without moving its anchor\n";
        return 1;
    }

    const VisibilitySettings standard{};
    const VisibilitySettings overview{.mode = DeclutterMode::overview};
    const VisibilitySettings full{.mode = DeclutterMode::full};
    constexpr double reportedScale = 13.8;
    const double previousMidSpacing = 17.0 + 8 * std::log2(1 + reportedScale / 2);
    const double standardMidSpacing = soundingSpacingPixels(reportedScale, standard);
    if (std::abs(soundingSpacingPixels(2, standard) - 25) > 1e-6 ||
        std::abs(soundingSpacingPixels(2, overview) - 25 * 1.55) > 1e-6 ||
        std::abs(soundingSpacingPixels(reportedScale, full) - previousMidSpacing * 0.70) > 1e-6) {
        std::cerr << "Sounding spacing should preserve close details and Full mode\n";
        return 1;
    }
    if (standardMidSpacing < previousMidSpacing + 17 || standardMidSpacing > previousMidSpacing + 18 ||
        soundingSpacingPixels(8, standard) <= 25 || soundingSpacingPixels(8, standard) >= standardMidSpacing ||
        std::abs(soundingSpacingPixels(reportedScale, overview) - standardMidSpacing * 1.55) > 1e-6 ||
        soundingSpacingPixels(1000, standard) != 65 ||
        soundingSpacingPixels(reportedScale, {.soundingDensity = 2.0F}) != standardMidSpacing / 2) {
        std::cerr << "Standard and Overview should thin mid-scale soundings progressively and honor density\n";
        return 1;
    }

    SoundingGrid grid;
    const double cellSize = std::ldexp(worldWidth, -20);
    const double spacing = 32;
    const Point shallow{0, 2};
    const Point other{0, 26};
    grid.reset(cellSize / spacing, spacing);
    grid.consider(other, 80, 2, 0);
    grid.consider(shallow, 3.2, 3, 1);
    grid.consider(shallow, std::numeric_limits<double>::quiet_NaN(), 1, 2, true);
    if (!grid.selected(shallow, 1) || grid.selected(other, 0)) {
        std::cerr << "A sounding cell should retain its least valid original depth\n";
        return 1;
    }
    grid.reset(cellSize * 0.7 / spacing, spacing);
    grid.consider(shallow, 3.2, 3, 1);
    grid.consider(other, 80, 2, 0);
    if (!grid.selected(shallow, 1) || grid.selected(other, 0)) {
        std::cerr << "Small zoom changes at a grid level boundary should preserve the previous density\n";
        return 1;
    }
    grid.reset(cellSize * 0.5 / spacing, spacing);
    grid.consider(shallow, 3.2, 3, 1);
    grid.consider(other, 80, 2, 0);
    if (!grid.selected(shallow, 1) || !grid.selected(other, 0)) {
        std::cerr << "Zooming in should expose an additional observation in the finer grid\n";
        return 1;
    }
    grid.reset(cellSize / spacing, spacing);
    grid.consider(shallow, 3.2, 3, 1);
    grid.consider(other, 10, 2, 0, true);
    const Point secondIsolated{0, 20};
    grid.consider(secondIsolated, 12, 4, 2, true);
    if (!grid.selected(other, 0) || !grid.selected(shallow, 1) || grid.selected(secondIsolated, 2)) {
        std::cerr << "The shallowest identified isolated shoal should be retained alongside the least depth\n";
        return 1;
    }
    grid.reset(cellSize / spacing, spacing);
    grid.consider(secondIsolated, 12, 4, 2, true);
    grid.consider(other, 10, 2, 0, true);
    grid.consider(shallow, 3.2, 3, 1, true);
    if (!grid.selected(other, 0) || !grid.selected(shallow, 1) || grid.selected(secondIsolated, 2)) {
        std::cerr << "A least depth marked as isolated should retain the next distinct isolated shoal\n";
        return 1;
    }
    const Point east{worldWidth / 2 - 0.01, 2};
    const Point west{-worldWidth / 2 + 0.01, 2};
    grid.reset(cellSize / spacing, spacing);
    grid.consider(east, 8, 2, 0);
    grid.consider(west, 8, 1, 1);
    if (grid.selected(east, 0) || !grid.selected(west, 1) || !grid.selected({west.x + worldWidth, west.y}, 1)) {
        std::cerr << "A sounding tie across the antimeridian should resolve by stable identity across world copies\n";
        return 1;
    }

    grid.reset(cellSize / spacing, spacing);
    for (std::size_t i = 0; i < 128; ++i) grid.consider({0, (i + 0.25) * cellSize}, 12, i, i);
    for (std::size_t i = 0; i < 128; ++i) {
        if (!grid.selected({0, (i + 0.25) * cellSize}, i)) {
            std::cerr << "Growing the sounding index should preserve previously selected observations\n";
            return 1;
        }
    }
}
