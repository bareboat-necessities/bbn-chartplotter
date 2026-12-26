/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

bool hasCode(const OGRFeature& feature, const char* field, int expected) {
    bool found = false;
    enc_codes::fieldCodes(feature, field, [&](int code) { found |= code == expected; });
    return found;
}

int firstCode(const OGRFeature& feature, const char* field) {
    std::optional<int> first;
    enc_codes::fieldCodes(feature, field, [&](int code) {
        if (!first) {
            first = code;
        }
    });
    return first.value_or(0);
}

AidColors MeshBuilder::aidColors(const OGRFeature& feature) {
    static constexpr std::array<Color, 14> colors{
        ink, color(252, 251, 234), ink, color(202, 42, 51), color(30, 153, 84),
        color(39, 107, 189), color(250, 210, 32), color(133, 137, 136),
        color(125, 83, 53), color(240, 180, 28), color(130, 85, 167),
        color(242, 127, 35), color(179, 41, 159), color(230, 127, 173),
    };
    AidColors result{{}, firstCode(feature, "COLPAT")};
    const auto add = [&](std::initializer_list<int> codes) {
        for (const auto code : codes) result.tints.push_back(colors[static_cast<unsigned>(code)]);
    };
    enc_codes::fieldCodes(feature, "COLOUR", [&](int code) {
        if (code > 0 && static_cast<unsigned>(code) < colors.size()) {
            result.tints.push_back(colors[static_cast<unsigned>(code)]);
        }
    });
    if (!result.tints.empty()) return result;
    // The IALA system gives these marks their colors when the chart does not.
    constexpr int white = 1, black = 2, red = 3, green = 4, yellow = 6, vertical = 2;
    const std::string_view name(feature.GetDefnRef()->GetName());
    if (name == "BOYCAR" || name == "BCNCAR") {
        switch (firstCode(feature, "CATCAM")) {
        case 1: add({black, yellow}); break;
        case 2: add({black, yellow, black}); break;
        case 3: add({yellow, black}); break;
        case 4: add({yellow, black, yellow}); break;
        default: break;
        }
    } else if (name == "BOYISD" || name == "BCNISD") {
        add({black, red, black});
    } else if (name == "BOYSAW" || name == "BCNSAW") {
        add({red, white, red, white});
        result.pattern = vertical;
    } else if (name == "BOYSPP" || name == "BCNSPP") {
        add({yellow});
    } else if (name == "BOYLAT" || name == "BCNLAT") {
        // Region B has the colors of region A the other way round.
        const auto side = firstCode(feature, "CATLAM"), system = firstCode(feature, "MARSYS");
        if ((system == 1 || system == 2) && side >= 1 && side <= 4) {
            // With the preferred channel to starboard, the mark is left to port.
            const bool port = side == 1 || side == 3;
            const int own = port == (system == 1) ? red : green, other = own == red ? green : red;
            if (side <= 2) add({own});
            else add({own, other, own});
        }
    }
    return result;
}

void MeshBuilder::sprite(Tile& tile, Point point, const BasicSymbols::Part& part, Color tint, Point at, Point scale,
                         double bearing) {
    const auto cosine = std::cos(bearing * std::numbers::pi / 180), sine = std::sin(bearing * std::numbers::pi / 180);
    const auto corner = [&](bool east, bool south) {
        const Point local{((east ? part.size.x : 0) - part.anchor.x) * scale.x,
                          (part.anchor.y - (south ? part.size.y : 0)) * scale.y};
        tile.vertices.push_back({static_cast<float>(point.x - tile.origin.x), static_cast<float>(point.y - tile.origin.y),
                                 static_cast<float>(at.x + local.x * cosine + local.y * sine),
                                 static_cast<float>(at.y - local.x * sine + local.y * cosine), tint,
                                 east ? part.u1 : part.u0, south ? part.v1 : part.v0});
    };
    tile.bounds.include(point);
    corner(false, false);
    corner(true, false);
    corner(false, true);
    corner(false, true);
    corner(true, false);
    corner(true, true);
}

void MeshBuilder::drawSymbol(Tile& tile, Point point, const SymbolLayers& symbol) {
    const auto& symbols = BasicSymbols::get();
    for (const auto& layer : symbol) {
        sprite(tile, point, symbols.part(layer.part), layer.tint, layer.at, {layer.scale, layer.scale}, layer.bearing);
    }
}

void MeshBuilder::figureStroke(Tile& tile, Point point, std::array<Point, 2> start, std::array<Point, 2> end,
                               Color tint) const {
    const auto add = [&](Point offset) {
        tile.vertices.push_back({static_cast<float>(point.x - tile.origin.x), static_cast<float>(point.y - tile.origin.y),
                                 static_cast<float>(offset.x), static_cast<float>(offset.y), tint, -1,
                                 minimumLightFigureScale, -static_cast<float>(nativePixel_)});
    };
    tile.bounds.include(point);
    // The order in which figurePen finds the two edges of a stroke.
    add(start[0]);
    add(start[1]);
    add(end[0]);
    add(start[1]);
    add(end[1]);
    add(end[0]);
}

void MeshBuilder::lightArc(Tile& tile, Point point, double radius, double start, double sweep, double width,
                           Color tint, bool dashed) const {
    // Three degrees keep the corners of the widest ring below a tenth of a pixel.
    const auto segments = std::max(1, static_cast<int>(std::ceil(sweep / 3)));
    const auto edges = [&](int index) {
        const auto bearing = start + sweep * index / segments;
        return std::array{polar(bearing, radius - width / 2), polar(bearing, radius + width / 2)};
    };
    for (int index = 0; index < segments; ++index) {
        if (!dashed || index % 2 == 0) figureStroke(tile, point, edges(index), edges(index + 1), tint);
    }
}

void MeshBuilder::lightLeg(Tile& tile, Point point, double bearing) const {
    constexpr double length = 25 * portrayal_pixels_per_mm, dash = 7, gap = 4, width = 0.32 * portrayal_pixels_per_mm;
    const auto edges = [&](double run) {
        const auto middle = polar(bearing, run);
        return std::array{polar(bearing - 90, width / 2, middle), polar(bearing + 90, width / 2, middle)};
    };
    for (double run = 0; run < length; run += dash + gap) {
        figureStroke(tile, point, edges(run), edges(std::min(run + dash, length)), ink);
    }
}

std::uint32_t MeshBuilder::drawLight(Tile& tile, Point point, const OGRFeature& feature, std::uint32_t firstBodyVertex) {
    const auto first = number(feature, "SECTR1");
    const auto second = number(feature, "SECTR2");
    const auto orientation = number(feature, "ORIENT");
    const auto nominalRange = number(feature, "VALNMR").value_or(0);
    std::vector<int> codes;
    enc_codes::fieldCodes(feature, "COLOUR", [&](int code) { codes.push_back(code); });
    // A light that shows white and another color takes the other one. White alone is yellow.
    const auto colored = codes.size() > 1 && codes[0] == 1 && (codes[1] == 3 || codes[1] == 4) ? 1U : 0U;
    const auto lightCode = codes.empty() ? 0 : codes[colored];
    const auto tints = aidColors(feature).tints;
    const auto tint = lightCode <= 1 || colored >= tints.size() ? color(255, 223, 52) : tints[colored];
    if (hasCode(feature, "CATLIT", 8) || hasCode(feature, "CATLIT", 11)) {
        drawSymbol(tile, point, lightSymbol(LightKind::flood, tint));
        return firstBodyVertex;
    }
    if (hasCode(feature, "CATLIT", 9)) {
        drawSymbol(tile, point, lightSymbol(LightKind::strip, tint));
        return firstBodyVertex;
    }
    const bool special = hasCode(feature, "CATLIT", 5) || hasCode(feature, "CATLIT", 6);
    const bool directional = hasCode(feature, "CATLIT", 1) || hasCode(feature, "CATLIT", 16);
    const bool sector = first && second && *first >= 0 && *first <= 360 && *second >= 0 && *second <= 360;
    const double sweep = sector ? std::fmod(*second - *first + 360.0, 360.0) : 0.0;
    const bool major = nominalRange >= 10 && !special && firstCode(feature, "LITCHR") != 12;
    std::optional<VisibilityController> controller;
    const auto markSector = [&] {
        auto sector = markVisibility_;
        sector.parent = sector.feature;
        sector.dependentGeometry = true;
        const auto end = static_cast<std::uint32_t>(tile.vertices.size());
        if (firstBodyVertex != end) {
            if (!controller) {
                controller = VisibilityController{point, markVisibility_, store_.supportBody(markVisibility_.parent, point)};
            }
            tile.markLayout({0, firstBodyVertex, end - firstBodyVertex, 0, LayoutKind::geometry, false, sector},
                            &*controller);
        }
        firstBodyVertex = end;
    };
    if (sweep > 0.01 || major) {
        // The ENC bearing is toward the light from seaward; draw the
        // coverage on the reciprocal true bearing from the light. The sizes
        // are those of the S-101 catalogue.
        const auto start = sweep > 0.01 ? *first + 180.0 : 0.0;
        const auto arc = sweep > 0.01 ? sweep : 360.0;
        const auto radius = (sweep > 0.01 ? 20 : 26) * double{portrayal_pixels_per_mm};
        const bool obscured = hasCode(feature, "LITVIS", 3) || hasCode(feature, "LITVIS", 7) ||
                              hasCode(feature, "LITVIS", 8);
        if (obscured) {
            lightArc(tile, point, radius, start, arc, 0.32 * portrayal_pixels_per_mm, ink, true);
        } else {
            lightArc(tile, point, radius, start, arc, 1.28 * portrayal_pixels_per_mm, ink);
            lightArc(tile, point, radius, start, arc, 0.64 * portrayal_pixels_per_mm, tint);
        }
        if (sweep > 0.01) {
            lightLeg(tile, point, start);
            lightLeg(tile, point, start + sweep);
        }
        markSector();
        drawSymbol(tile, point, {{"dot", ink}});
    } else {
        if (directional && orientation && *orientation >= 0 && *orientation <= 360) {
            lightLeg(tile, point, *orientation + 180.0);
            markSector();
        }
        drawSymbol(tile, point, lightSymbol(LightKind::flare, tint, lightCode == 4 ? 135.0 : 45.0));
    }
    return firstBodyVertex;
}

SymbolLayers MeshBuilder::landmarkLayers(Point point, const OGRFeature& feature) {
    const bool lighthouse = hasCode(feature, "FUNCTN", 33) ||
                            reliefKind(point, Mark::landmark, feature) == ReliefKind::lighthouse;
    if (lighthouse) return lighthouseSymbol(aidColors(feature));
    const auto category = firstCode(feature, "CATLMK");
    constexpr int tower = 17, mast = 7;
    const bool aerial = category == tower && (hasCode(feature, "FUNCTN", 30) || hasCode(feature, "FUNCTN", 31));
    return landmarkSymbol(aerial ? mast : category); // Television or radio.
}

// Buildings and other objects ashore. One without a symbol of its own has a
// small ring at its position, but none in the middle of an area.
SymbolLayers MeshBuilder::structureLayers(const OGRFeature& feature) {
    const std::string_view name(feature.GetDefnRef()->GetName());
    const auto function = [&](std::initializer_list<int> codes) {
        return std::ranges::any_of(codes, [&](int code) { return hasCode(feature, "FUNCTN", code); });
    };
    constexpr int monument = 9, dome = 15, tower = 17, spire = 20;
    if (function({33})) return lighthouseSymbol(aidColors(feature));
    if (function({20, 21})) return landmarkSymbol(spire); // Church or chapel.
    if (function({26, 27})) return landmarkSymbol(dome); // Mosque or marabout.
    if (function({22, 23, 24, 25})) return landmarkSymbol(monument); // Temples and shrines.
    if (name == "SILTNK" && firstCode(feature, "CATSIL") == 4) return landmarkSymbol(tower);
    if (!isPoint(feature)) return {};
    if (name == "BUISGL") return {{"dolphin", ink, {}, 1.2}, {"dolphin", landDetail}}; // Not to be taken for an islet.
    return {{"position", landFill}, {"position:edge", ink}};
}

void MeshBuilder::drawMark(Point point, Mark mark, const OGRFeature& feature) {
    if (mark == Mark::none) {
        return;
    }
    const bool hazardous = mark == Mark::rock || mark == Mark::wreck || mark == Mark::obstruction;
    const Pass pass = hazardous || mark == Mark::islet ? Pass::hazardSymbols : mark == Mark::light ? Pass::lights : Pass::aids;
    const auto cutoff = markVisibility_.ruleOverridesSource ? 0.0 : markVisibility_.sourceScale * projectedPixel_;
    auto& tile = tileFor(pass, cutoff, point, ChartLayer::symbols);
    auto first = static_cast<std::uint32_t>(tile.vertices.size());
    const auto draw = [&](const SymbolLayers& symbol) { drawSymbol(tile, point, symbol); };
    switch (mark) {
    case Mark::buoy: draw(buoySymbol(firstCode(feature, "BOYSHP"), aidColors(feature))); break;
    case Mark::beacon: draw(beaconSymbol(firstCode(feature, "BCNSHP"), aidColors(feature))); break;
    case Mark::light: first = drawLight(tile, point, feature, first); break;
    case Mark::lightFloat: draw(lightFloatSymbol(aidColors(feature))); break;
    case Mark::lightVessel: draw(lightVesselSymbol(aidColors(feature))); break;
    case Mark::topmark: draw(topmarkSymbol(firstCode(feature, "TOPSHP"), aidColors(feature), true)); break;
    case Mark::daymark: draw(topmarkSymbol(firstCode(feature, "TOPSHP"), aidColors(feature), false)); break;
    case Mark::mooring: {
        const auto category = firstCode(feature, "CATMOR");
        draw(category == 7 ? buoySymbol(firstCode(feature, "BOYSHP"), aidColors(feature)) : mooringSymbol(category));
        break;
    }
    case Mark::pile: draw({{"dot", ink}}); break;
    case Mark::anchor: draw(anchorSymbol()); break;
    case Mark::berth: draw(berthSymbol()); break;
    case Mark::pilot: draw(pilotSymbol()); break;
    case Mark::radarBeacon: draw(radarBeaconSymbol()); break;
    case Mark::fogSignal: draw(fogSignalSymbol()); break;
    case Mark::rock:
    case Mark::wreck:
    case Mark::obstruction: {
        const auto hazard = mark == Mark::rock ? Hazard::rock : mark == Mark::wreck ? Hazard::wreck : Hazard::obstruction;
        draw(hazardSymbol(hazard, firstCode(feature, "WATLEV"),
                          hazard == Hazard::rock ? 0 : firstCode(feature, hazard == Hazard::wreck ? "CATWRK" : "CATOBS"),
                          dangerWater(feature, safetyContour_)));
        break;
    }
    case Mark::islet: draw(isletSymbol()); break;
    case Mark::landmark: draw(landmarkLayers(point, feature)); break;
    case Mark::structure: draw(structureLayers(feature)); break;
    case Mark::sign: draw(signRow(signsFor(feature.GetDefnRef()->GetName(), feature))); break;
    case Mark::none: break;
    }
    if (const auto relief = reliefKind(point, mark, feature)) tile.markRelief(*relief, first);
    markAnnotation(tile, nextLayoutGroup(), first, LayoutKind::symbol, markVisibility_, markRank_);
    if (mark == Mark::topmark) store_.addObstacle({point, {-6, 15, 6, 31}, limit(feature, 2.5)}); // Keep text off it.
    if (hazardous) {
        constexpr double hazardDepthBaseline = -20; // Below the dotted circle.
        if (const auto depth = hazardDepth(feature)) {
            const auto textCutoff = limit(feature, 6); // As far out as most views show the symbol.
            const VisibilityMetadata text{.feature = markVisibility_.feature, .parent = markVisibility_.feature,
                .sourceScale = markVisibility_.sourceScale, .category = VisibilityClass::annotation,
                .source = markVisibility_.source};
            const auto width = drawDepthLabel(Pass::hazardSymbols, textCutoff, point, *depth, hazardDepthBaseline, text);
            if (width > 0) {
                const double extent = width * 0.5 + 1.5;
                store_.addObstacle({point, {-extent, hazardDepthBaseline - 4, extent, -3}, textCutoff});
            }
        }
    }
}

std::optional<ReliefKind> MeshBuilder::reliefKind(Point point, Mark mark, const OGRFeature& feature) {
    const bool body = mark == Mark::buoy || mark == Mark::lightFloat || mark == Mark::lightVessel ||
                      (mark == Mark::mooring && firstCode(feature, "CATMOR") == 7);
    if (body) return store_.firstBuoy(point) ? std::optional(ReliefKind::buoy) : std::nullopt;
    if (mark != Mark::light && mark != Mark::topmark && mark != Mark::landmark) return std::nullopt;
    const auto anchor = associationAnchor(feature.GetGeometryRef());
    if (!anchor) return std::nullopt;
    const auto aids = store_.reliefAids(*anchor);
    const auto has = [&](ReliefAid aid) { return (aids & reliefAidBit(aid)) != 0; };
    if (has(ReliefAid::beacon)) return std::nullopt;
    if (has(ReliefAid::floating)) {
        return mark == Mark::landmark ? std::nullopt : std::optional(ReliefKind::buoy);
    }
    const bool landmark = mark != Mark::landmark || std::string_view(feature.GetDefnRef()->GetName()) == "LNDMRK";
    if (mark != Mark::topmark && landmark && has(ReliefAid::light) && has(ReliefAid::structure)) {
        return ReliefKind::lighthouse;
    }
    return std::nullopt;
}

} // namespace basic_enc_detail

} // namespace chart
