/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

bool MeshBuilder::hasCode(const OGRFeature& feature, const char* field, int expected) {
    bool found = false;
    enc_codes::fieldCodes(feature, field, [&](int code) { found |= code == expected; });
    return found;
}

int MeshBuilder::firstCode(const OGRFeature& feature, const char* field) {
    std::optional<int> first;
    enc_codes::fieldCodes(feature, field, [&](int code) {
        if (!first) {
            first = code;
        }
    });
    return first.value_or(0);
}

std::vector<Color> MeshBuilder::aidColors(const OGRFeature& feature) {
    static constexpr std::array<Color, 14> colors{
        ink, color(252, 251, 234), ink, color(202, 42, 51), color(30, 153, 84),
        color(39, 107, 189), color(250, 210, 32), color(133, 137, 136),
        color(125, 83, 53), color(240, 180, 28), color(130, 85, 167),
        color(242, 127, 35), color(179, 41, 159), color(230, 127, 173),
    };
    std::vector<Color> result;
    enc_codes::fieldCodes(feature, "COLOUR", [&](int code) {
        if (code > 0 && static_cast<unsigned>(code) < colors.size()) {
            result.push_back(colors[static_cast<unsigned>(code)]);
        }
    });
    if (result.empty()) {
        result.push_back(ink);
    }
    return result;
}

void MeshBuilder::pixelDisc(Tile& tile, Point point, Point center, double radius, Color tint) {
    constexpr int segments = 16;
    Point first = polar(0, radius, center);
    for (int index = 1; index <= segments; ++index) {
        const auto next = polar(360.0 * index / segments, radius, center);
        pixelTriangle(tile, point, center, first, next, tint);
        first = next;
    }
}

void MeshBuilder::pixelArc(Tile& tile, Point point, Point center, double radius, double start, double sweep,
                     double width, Color tint, bool dashed) {
    if (sweep < 0.01) {
        return;
    }
    const auto segments = std::max(1, static_cast<int>(std::ceil(sweep / (radius > 20 ? 4.0 : 15.0))));
    for (int index = 0; index < segments; ++index) {
        if (dashed && index % 2 != 0) {
            continue;
        }
        pixelStroke(tile, point, polar(start + sweep * index / segments, radius, center),
                    polar(start + sweep * (index + 1) / segments, radius, center), width, tint);
    }
}

void MeshBuilder::pixelPolygon(Tile& tile, Point point, std::span<const Point> polygon, Color tint) {
    for (std::size_t index = 2; index < polygon.size(); ++index) {
        pixelTriangle(tile, point, polygon.front(), polygon[index - 1], polygon[index], tint);
    }
}

void MeshBuilder::pixelOutline(Tile& tile, Point point, std::span<const Point> polygon,
                         double width, Color tint) {
    for (std::size_t index = 0; index < polygon.size(); ++index) {
        const auto first = polygon[index];
        const auto next = polygon[(index + 1) % polygon.size()];
        if (first.x != next.x || first.y != next.y) {
            pixelStroke(tile, point, first, next, width, tint);
        }
    }
}

double MeshBuilder::colorAxis(Point point, int pattern) {
    if (pattern == 2) {
        return point.x;
    }
    if (pattern == 3) {
        return point.x - point.y;
    }
    return -point.y; // S-57 records horizontal colours from top to bottom.
}

std::vector<Point> MeshBuilder::clipColorBand(std::span<const Point> polygon, int pattern,
                                        double boundary, bool lower) {
    std::vector<Point> clipped;
    if (polygon.empty()) {
        return clipped;
    }
    auto first = polygon.back();
    auto firstDistance = colorAxis(first, pattern) - boundary;
    for (const auto next : polygon) {
        const auto nextDistance = colorAxis(next, pattern) - boundary;
        const bool firstInside = lower ? firstDistance >= 0 : firstDistance <= 0;
        const bool nextInside = lower ? nextDistance >= 0 : nextDistance <= 0;
        if (firstInside != nextInside) {
            const auto t = firstDistance / (firstDistance - nextDistance);
            clipped.push_back({first.x + t * (next.x - first.x), first.y + t * (next.y - first.y)});
        }
        if (nextInside) {
            clipped.push_back(next);
        }
        first = next;
        firstDistance = nextDistance;
    }
    return clipped;
}

void MeshBuilder::paintAidBody(Tile& tile, Point point, std::initializer_list<Point> corners,
                         const OGRFeature& feature) {
    const std::span polygon(corners.begin(), corners.size());
    const auto tones = aidColors(feature);
    const auto pattern = firstCode(feature, "COLPAT");
    pixelPolygon(tile, point, polygon, tones.front());
    if (tones.size() > 1) {
        if (pattern == 6) {
            pixelOutline(tile, point, polygon, 2.9, tones[1]);
        } else if (pattern == 4) {
            const auto [left, right] = std::ranges::minmax_element(polygon, {}, &Point::x);
            const auto [bottom, top] = std::ranges::minmax_element(polygon, {}, &Point::y);
            const auto middleX = (left->x + right->x) * 0.5;
            const auto middleY = (bottom->y + top->y) * -0.5;
            for (int column = 0; column != 2; ++column) {
                const auto half = clipColorBand(polygon, 2, middleX, column != 0);
                for (int row = 0; row != 2; ++row) {
                    const auto square = clipColorBand(half, 1, middleY, row != 0);
                    const auto color = tones[(tones.size() == 2 ? row + column : row * 2 + column) %
                                             tones.size()];
                    pixelPolygon(tile, point, square, color);
                }
            }
        } else {
            const auto [first, last] = std::ranges::minmax_element(polygon, {},
                [pattern](Point p) { return colorAxis(p, pattern); });
            const auto minimum = colorAxis(*first, pattern);
            const auto thickness = (colorAxis(*last, pattern) - minimum) / tones.size();
            for (std::size_t band = 1; band < tones.size(); ++band) {
                const auto lower = minimum + band * thickness;
                auto clipped = clipColorBand(polygon, pattern, lower, true);
                clipped = clipColorBand(clipped, pattern, lower + thickness, false);
                pixelPolygon(tile, point, clipped, tones[band]);
            }
        }
    }
    pixelOutline(tile, point, polygon, 1.45, ink);
}

void MeshBuilder::drawBuoy(Tile& tile, Point point, const OGRFeature& feature) {
    switch (firstCode(feature, "BOYSHP")) {
    case 1: // Conical buoy.
        paintAidBody(tile, point, {{-6, 2}, {6, 2}, {3, 10}, {0, 14}, {-3, 9}}, feature);
        break;
    case 3: // Spherical buoy.
        paintAidBody(tile, point, {{-5, 2}, {5, 2}, {7, 5}, {6, 9}, {3, 12}, {-2, 11}, {-6, 7}}, feature);
        break;
    case 4: // Pillar buoy.
        paintAidBody(tile, point, {{-6, 2}, {6, 2}, {5, 5}, {-5, 5}}, feature);
        paintAidBody(tile, point, {{-2.5, 5}, {2.5, 5}, {4, 15}, {-0.5, 15}}, feature);
        break;
    case 5: // Spar buoy.
        paintAidBody(tile, point, {{-3.5, 2}, {1.5, 2}, {5, 15}, {0.5, 15}}, feature);
        break;
    case 6: // Barrel buoy.
        paintAidBody(tile, point, {{-7, 3}, {-4, 2}, {5, 2}, {7, 5}, {6, 9}, {-5, 9}, {-7, 6}}, feature);
        break;
    case 7: // Superbuoy.
        paintAidBody(tile, point, {{-9, 2}, {9, 2}, {8, 8}, {-8, 8}}, feature);
        pixelStroke(tile, point, {0, 8}, {0, 15}, 1.55, ink);
        pixelStroke(tile, point, {-4, 13}, {4, 13}, 1.2, ink);
        break;
    case 8: // Ice buoy.
        paintAidBody(tile, point, {{-7, 4}, {-3, 2}, {4, 2}, {8, 6}, {4, 12}, {-3, 10}}, feature);
        break;
    default: // Can buoy and generic floating aids.
        paintAidBody(tile, point, {{-6, 2}, {6, 2}, {8, 10}, {-4, 10}}, feature);
        break;
    }
    pixelArc(tile, point, {}, 2.3, 0, 360, 1.1, ink);
}

void MeshBuilder::drawBeacon(Tile& tile, Point point, const OGRFeature& feature) {
    switch (firstCode(feature, "BCNSHP")) {
    case 2: // Withy.
        pixelStroke(tile, point, {}, {0, 13}, 1.5, ink);
        pixelStroke(tile, point, {0, 10}, {-3.7, 15}, 1.3, ink);
        pixelStroke(tile, point, {0, 10}, {3.7, 15}, 1.3, ink);
        break;
    case 3: // Beacon tower.
        paintAidBody(tile, point, {{-4.5, 2}, {4.5, 2}, {2.5, 14}, {-2.5, 14}}, feature);
        break;
    case 4: // Lattice beacon.
        pixelStroke(tile, point, {-5.2, 2}, {-2.4, 14}, 1.6, ink);
        pixelStroke(tile, point, {5.2, 2}, {2.4, 14}, 1.6, ink);
        pixelStroke(tile, point, {-4.8, 3}, {3.1, 11}, 1.3, ink);
        pixelStroke(tile, point, {4.8, 3}, {-3.1, 11}, 1.3, ink);
        pixelStroke(tile, point, {-3.2, 11}, {3.2, 11}, 1.3, ink);
        break;
    case 6: // Cairn.
        paintAidBody(tile, point, {{-7, 2}, {7, 2}, {3, 8}, {-2.5, 11}}, feature);
        break;
    case 7: // Buoyant beacon.
        drawBuoy(tile, point, feature);
        return;
    default: // Stake, pile, or generic fixed aid.
        pixelStroke(tile, point, {}, {0, 9}, 1.7, ink);
        paintAidBody(tile, point, {{-5, 8}, {5, 8}, {5, 15}, {-5, 15}}, feature);
        break;
    }
    pixelDisc(tile, point, {}, 1.6, ink);
}

void MeshBuilder::drawTopmark(Tile& tile, Point point, const OGRFeature& feature, bool attached) {
    const auto tint = aidColors(feature).front();
    const double y = attached ? 20.0 : 8.0;
    const auto shape = firstCode(feature, "TOPSHP");
    const auto cone = [&](double center, bool up) {
        const double sign = up ? 1 : -1;
        pixelTriangle(tile, point, {-4, center - 2.5 * sign}, {4, center - 2.5 * sign},
                      {0, center + 3.5 * sign}, tint);
    };
    const auto sphere = [&](double center) { pixelDisc(tile, point, {0, center}, 3.5, tint); };
    const auto cross = [&](double center, bool upright) {
        if (upright) {
            pixelStroke(tile, point, {-4, center}, {4, center}, 1.6, tint);
            pixelStroke(tile, point, {0, center - 4}, {0, center + 4}, 1.6, tint);
        } else {
            pixelStroke(tile, point, {-3.5, center - 3.5}, {3.5, center + 3.5}, 1.6, tint);
            pixelStroke(tile, point, {-3.5, center + 3.5}, {3.5, center - 3.5}, 1.6, tint);
        }
    };
    const auto diamond = [&](double center) {
        pixelTriangle(tile, point, {-4, center}, {4, center}, {0, center + 4}, tint);
        pixelTriangle(tile, point, {-4, center}, {4, center}, {0, center - 4}, tint);
    };
    pixelStroke(tile, point, {0, attached ? 13.0 : 0.0}, {0, y - 2}, 1.3, ink);
    switch (shape) {
    case 1: case 24: cone(y, true); break;
    case 2: case 25: cone(y, false); break;
    case 3: case 26: sphere(y); break;
    case 4: sphere(y); sphere(y + 8); break;
    case 7: cross(y, false); break;
    case 8: cross(y, true); break;
    case 9: case 12: diamond(y); break;
    case 10: cone(y, true); cone(y + 8, false); break;
    case 11: cone(y, false); cone(y + 8, true); break;
    case 13: cone(y, true); cone(y + 8, true); break;
    case 14: cone(y, false); cone(y + 8, false); break;
    case 15: case 16: {
        const double direction = shape == 15 ? 1 : -1;
        pixelStroke(tile, point, {0, y - 3}, {0, y + 3}, 1.5, tint);
        pixelStroke(tile, point, {0, y}, {-4, y + direction * 4}, 1.5, tint);
        pixelStroke(tile, point, {0, y}, {4, y + direction * 4}, 1.5, tint);
        break;
    }
    case 17: pixelBox(tile, point, 0, y, 7, 4, tint); break;
    case 18: diamond(y); sphere(y + 8); break;
    case 20: pixelBox(tile, point, -5, y - 2.5, 10, 5, tint); break;
    case 21: pixelBox(tile, point, -2.5, y - 4, 5, 8, tint); break;
    case 22: case 23: {
        const double sign = shape == 22 ? 1 : -1;
        const std::array<Point, 4> plate{{{-4.5, y - 3 * sign}, {4.5, y - 3 * sign},
                           {2.5, y + 3 * sign}, {-2.5, y + 3 * sign}}};
        pixelPolygon(tile, point, plate, tint);
        break;
    }
    case 27: cross(y, true); cross(y + 9, true); break;
    case 28:
        pixelStroke(tile, point, {0, y - 3}, {0, y + 3}, 1.8, tint);
        pixelStroke(tile, point, {-4, y + 3}, {4, y + 3}, 1.8, tint);
        break;
    case 29: sphere(y); cone(y + 8, true); break;
    case 30: sphere(y); cross(y + 9, true); break;
    case 31: sphere(y); diamond(y + 9); break;
    case 32: cone(y, true); sphere(y + 8); break;
    default: pixelBox(tile, point, -3.5, y - 3.5, 7, 7, tint); break;
    }
}

void MeshBuilder::lightLeg(Tile& tile, Point point, double direction, double length) {
    for (double run = 4; run < length; run += 8) {
        pixelStroke(tile, point, polar(direction, run), polar(direction, std::min(run + 4.5, length)),
                    0.95, ink);
    }
}

std::uint32_t MeshBuilder::drawLight(Tile& tile, Point point, const OGRFeature& feature, std::uint32_t firstBodyVertex) {
    const auto first = number(feature, "SECTR1");
    const auto second = number(feature, "SECTR2");
    const auto orientation = number(feature, "ORIENT");
    const auto nominalRange = number(feature, "VALNMR").value_or(0);
    const auto lightCode = firstCode(feature, "COLOUR");
    const auto tint = lightCode == 0 || lightCode == 1 ? color(255, 223, 52) : aidColors(feature).front();
    if (hasCode(feature, "CATLIT", 8) || hasCode(feature, "CATLIT", 11)) {
        const std::array<Point, 4> beam{{{-6, 3}, {6, 3}, {2, -3}, {-2, -3}}};
        pixelPolygon(tile, point, beam, tint);
        pixelOutline(tile, point, beam, 1.15, ink);
        pixelStroke(tile, point, {-5, 5}, {5, 5}, 1.1, ink);
        return firstBodyVertex;
    }
    if (hasCode(feature, "CATLIT", 9)) {
        const std::array<Point, 4> detector{{{0, 5}, {4, 0}, {0, -5}, {-4, 0}}};
        pixelOutline(tile, point, detector, 1.4, purple);
        pixelDisc(tile, point, {}, 1.5, ink);
        return firstBodyVertex;
    }
    const bool special = hasCode(feature, "CATLIT", 5) || hasCode(feature, "CATLIT", 6);
    const bool directional = hasCode(feature, "CATLIT", 1) || hasCode(feature, "CATLIT", 16);
    const bool sector = first && second && *first >= 0 && *first <= 360 && *second >= 0 && *second <= 360;
    const double sweep = sector ? std::fmod(*second - *first + 360.0, 360.0) : 0.0;
    constexpr double majorRadius = 76;
    constexpr double normalRadius = 54;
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
        // coverage on the reciprocal true bearing from the light.
        const auto start = sweep > 0.01 ? *first + 180.0 : 0.0;
        const auto arc = sweep > 0.01 ? sweep : 360.0;
        const auto radius = major ? majorRadius : normalRadius;
        const bool obscured = hasCode(feature, "LITVIS", 3) || hasCode(feature, "LITVIS", 7) ||
                              hasCode(feature, "LITVIS", 8);
        pixelArc(tile, point, {}, radius, start, arc, 3.1, ink, obscured);
        if (!obscured) {
            pixelArc(tile, point, {}, radius, start, arc, 1.6, tint);
        }
        if (sweep > 0.01) {
            lightLeg(tile, point, start, radius);
            lightLeg(tile, point, start + sweep, radius);
        }
        markSector();
    } else {
        const bool oriented = directional && orientation && *orientation >= 0 && *orientation <= 360;
        const double bearing = oriented ? *orientation + 180.0 : lightCode == 4 ? 135.0 : 45.0;
        if (oriented) {
            lightLeg(tile, point, bearing, 42);
            markSector();
        }
        const std::array flare{polar(bearing, 1.4), polar(bearing - 18, 14),
                               polar(bearing, 16), polar(bearing + 18, 14)};
        pixelPolygon(tile, point, flare, tint);
        pixelOutline(tile, point, flare, 1.0, ink);
    }
    pixelDisc(tile, point, {}, 2.05, ink);
    return firstBodyVertex;
}

void MeshBuilder::drawAnchor(Tile& tile, Point point) {
    pixelArc(tile, point, {0, 6}, 2.1, 0, 360, 1.15, purple);
    pixelStroke(tile, point, {0, 4}, {0, -6}, 1.4, purple);
    pixelStroke(tile, point, {-4, 2}, {4, 2}, 1.3, purple);
    pixelArc(tile, point, {0, -1}, 6, 100, 160, 1.25, purple);
    pixelTriangle(tile, point, {-6.1, -0.5}, {-7.6, -4.5}, {-3.2, -2.8}, purple);
    pixelTriangle(tile, point, {6.1, -0.5}, {7.6, -4.5}, {3.2, -2.8}, purple);
}

void MeshBuilder::drawLandmark(Tile& tile, Point point, const OGRFeature& feature) {
    switch (firstCode(feature, "CATLMK")) {
    case 3: case 7: case 17: case 20:
        pixelStroke(tile, point, {-4, -4}, {0, 8}, 1.6, ink);
        pixelStroke(tile, point, {4, -4}, {0, 8}, 1.6, ink);
        pixelStroke(tile, point, {-4, -4}, {4, -4}, 1.6, ink);
        pixelStroke(tile, point, {-2.4, 1}, {2.4, 1}, 1.4, ink);
        break;
    case 13:
        pixelDisc(tile, point, {0, 5}, 1.7, ink);
        pixelStroke(tile, point, {0, 3}, {0, -3}, 2.0, ink);
        pixelStroke(tile, point, {-3, -4}, {3, -4}, 1.6, ink);
        break;
    default:
        pixelArc(tile, point, {}, 4.2, 0, 360, 1.35, ink);
        pixelDisc(tile, point, {}, 1.25, ink);
        break;
    }
}

void MeshBuilder::drawHazard(Tile& tile, Point point, Mark mark, const OGRFeature& feature) {
    const auto waterLevel = firstCode(feature, "WATLEV");
    const bool exposed = waterLevel == 1 || waterLevel == 2;
    const auto wreckType = mark == Mark::wreck ? firstCode(feature, "CATWRK") : 0;
    if (mark == Mark::wreck && (exposed || wreckType == 4 || wreckType == 5)) {
        const std::array<Point, 4> hull{{{-8, 2}, {8, 2}, {5, -3.5}, {-5, -3.5}}};
        pixelPolygon(tile, point, hull, ink);
        pixelStroke(tile, point, {0, 2}, {0, 8}, 1.4, ink);
        pixelStroke(tile, point, {-3, 5}, {3, 5}, 1.2, ink);
        return;
    }
    if (mark == Mark::rock) {
        pixelStroke(tile, point, {-3.5, -3.5}, {3.5, 3.5}, 1.55, ink);
        pixelStroke(tile, point, {-3.5, 3.5}, {3.5, -3.5}, 1.55, ink);
        if (waterLevel == 4 || waterLevel == 5) {
            for (int bearing = 0; bearing < 360; bearing += 90) {
                pixelDisc(tile, point, polar(bearing, 4.2), 0.9, ink);
            }
            return;
        }
    } else if (mark == Mark::wreck) {
        pixelStroke(tile, point, {-5, 0}, {5, 0}, 1.35, ink);
        pixelStroke(tile, point, {-3.5, -1.9}, {-2.5, 2}, 1.2, ink);
        pixelStroke(tile, point, {0, -2.2}, {0, 2.2}, 1.2, ink);
        pixelStroke(tile, point, {3.5, -1.9}, {2.5, 2}, 1.2, ink);
    } else if (exposed) {
        pixelBox(tile, point, -2, -2, 4, 4, ink);
    }
    for (int bearing = 0; bearing < 360; bearing += 30) {
        pixelDisc(tile, point, polar(bearing, 7), 0.62, ink);
    }
}

void MeshBuilder::drawMark(Point point, Mark mark, const OGRFeature& feature) {
    if (mark == Mark::none) {
        return;
    }
    const bool hazardous = mark == Mark::rock || mark == Mark::wreck || mark == Mark::obstruction;
    const Pass pass = hazardous ? Pass::hazardSymbols : mark == Mark::light ? Pass::lights : Pass::aids;
    const auto cutoff = markVisibility_.ruleOverridesSource ? 0.0 : markVisibility_.sourceScale * projectedPixel_;
    auto& tile = tileFor(pass, cutoff, point, ChartLayer::symbols);
    auto first = static_cast<std::uint32_t>(tile.vertices.size());
    switch (mark) {
    case Mark::buoy: drawBuoy(tile, point, feature); break;
    case Mark::beacon: drawBeacon(tile, point, feature); break;
    case Mark::light: first = drawLight(tile, point, feature, first); break;
    case Mark::lightFloat:
        paintAidBody(tile, point, {{-6, 1}, {6, 1}, {7, 5}, {-7, 5}}, feature);
        pixelStroke(tile, point, {0, 6}, {0, 12}, 1.4, ink);
        pixelDisc(tile, point, {0, 12}, 2.0, color(255, 223, 52));
        break;
    case Mark::lightVessel:
        paintAidBody(tile, point, {{-7, 3}, {8, 3}, {5, -2}, {-5, -2}}, feature);
        pixelStroke(tile, point, {0, 3}, {0, 11}, 1.45, ink);
        pixelStroke(tile, point, {-3, 9}, {3, 9}, 1.15, ink);
        pixelDisc(tile, point, {0, 11}, 1.9, color(255, 223, 52));
        break;
    case Mark::topmark: drawTopmark(tile, point, feature, true); break;
    case Mark::daymark: drawTopmark(tile, point, feature, false); break;
    case Mark::mooring: {
        const auto category = firstCode(feature, "CATMOR");
        if (category == 7) {
            drawBuoy(tile, point, feature);
        } else if (category == 1 || category == 2) {
            pixelBox(tile, point, -2.8, -2.8, 5.6, 5.6, ink);
            pixelBox(tile, point, -1.5, -1.5, 3, 3, color(225, 184, 116));
        } else {
            pixelDisc(tile, point, {}, 2.0, ink);
        }
        break;
    }
    case Mark::anchor: drawAnchor(tile, point); break;
    case Mark::berth: pixelArc(tile, point, {}, 5.6, 0, 360, 1.05, purple); break;
    case Mark::pilot:
        pixelArc(tile, point, {}, 6.5, 0, 360, 1.2, purple);
        pixelDisc(tile, point, {}, 1.6, purple);
        break;
    case Mark::radarBeacon:
        pixelBox(tile, point, -1.8, -1.8, 3.6, 3.6, purple);
        pixelArc(tile, point, {}, 6, 0, 360, 1.2, purple, true);
        break;
    case Mark::fogSignal:
        pixelTriangle(tile, point, {1, -1}, {6, -3}, {6, 3}, ink);
        pixelArc(tile, point, {5, 0}, 5.5, 30, 120, 1.05, purple);
        pixelArc(tile, point, {5, 0}, 8, 30, 120, 1.05, purple);
        break;
    case Mark::wreck: case Mark::rock: case Mark::obstruction:
        drawHazard(tile, point, mark, feature);
        break;
    case Mark::landmark: drawLandmark(tile, point, feature); break;
    case Mark::restricted:
        pixelArc(tile, point, {}, 6, 0, 360, 1.1, purple);
        pixelStroke(tile, point, {-4.5, 0}, {4.5, 0}, 1.3, purple);
        break;
    case Mark::none: break;
    }
    if (const auto relief = reliefKind(point, mark, feature)) tile.markRelief(*relief, first);
    markAnnotation(tile, nextLayoutGroup(), first, LayoutKind::symbol, markVisibility_);
    if (hazardous) {
        if (const auto depth = hazardDepth(feature)) {
            const auto textCutoff = limit(feature, 1.5);
            const VisibilityMetadata text{.feature = markVisibility_.feature, .parent = markVisibility_.feature,
                .sourceScale = markVisibility_.sourceScale, .category = VisibilityClass::annotation,
                .source = markVisibility_.source};
            const auto width = drawDepthLabel(Pass::hazardSymbols, textCutoff, point, *depth, -15, text);
            if (width > 0) {
                const double extent = width * 0.5 + 1.5;
                store_.addObstacle({point, {-extent, -19, extent, -3}, textCutoff});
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
