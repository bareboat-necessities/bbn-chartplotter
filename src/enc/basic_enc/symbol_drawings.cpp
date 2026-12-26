/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"
#include "enc/basic_enc/symbols.hpp"

#include <cairo.h>

#include <format>
#include <initializer_list>

namespace chart {

namespace basic_enc_detail {

namespace {

constexpr double tau = 2 * std::numbers::pi;
// Bodies change color at multiples of one sixtieth, which suits up to six bands.
constexpr unsigned bandUnits = 60;
constexpr std::size_t maximumBands = 6;

void polygon(cairo_t* c, std::initializer_list<Point> points) {
    cairo_new_sub_path(c);
    for (const auto& p : points) cairo_line_to(c, p.x, p.y);
    cairo_close_path(c);
}

void circle(cairo_t* c, Point center, double radius) {
    cairo_new_sub_path(c);
    cairo_arc(c, center.x, center.y, radius, 0, tau);
    cairo_close_path(c);
}

void disc(cairo_t* c, Point center, double radius) {
    circle(c, center, radius);
    cairo_fill(c);
}

void stroke(cairo_t* c, double width) {
    cairo_set_line_width(c, width);
    cairo_stroke(c);
}

void ring(cairo_t* c, Point center, double radius, double width) {
    circle(c, center, radius);
    stroke(c, width);
}

void line(cairo_t* c, Point a, Point b, double width) {
    cairo_move_to(c, a.x, a.y);
    cairo_line_to(c, b.x, b.y);
    stroke(c, width);
}

void box(cairo_t* c, double west, double south, double width, double height, double radius) {
    const double east = west + width, north = south + height, quarter = tau / 4;
    cairo_new_sub_path(c);
    cairo_arc(c, east - radius, south + radius, radius, -quarter, 0);
    cairo_arc(c, east - radius, north - radius, radius, 0, quarter);
    cairo_arc(c, west + radius, north - radius, radius, quarter, 2 * quarter);
    cairo_arc(c, west + radius, south + radius, radius, 2 * quarter, 3 * quarter);
    cairo_close_path(c);
}

struct Shape {
    std::string_view name;
    void (*paint)(cairo_t*);
};

// Paths of the parts that carry the colors of an aid.
constexpr Shape bodies[]{
    {"can", [](cairo_t* c) { polygon(c, {{-6.8, 0}, {6.8, 0}, {5.4, 14.5}, {-5.4, 14.5}}); }},
    {"cone", [](cairo_t* c) {
        cairo_move_to(c, -7.2, 0);
        cairo_line_to(c, 7.2, 0);
        cairo_curve_to(c, 6.4, 6, 3.8, 11, 0, 15);
        cairo_curve_to(c, -3.8, 11, -6.4, 6, -7.2, 0);
        cairo_close_path(c);
    }},
    {"sphere", [](cairo_t* c) {
        const double low = std::asin(6.9 / 7.6);
        cairo_new_sub_path(c);
        cairo_arc(c, 0, 6.9, 7.6, -low, tau / 2 + low);
        cairo_close_path(c);
    }},
    {"pillar", [](cairo_t* c) {
        polygon(c, {{-6.8, 0}, {6.8, 0}, {3.2, 4.6}, {2.1, 16}, {-2.1, 16}, {-3.2, 4.6}});
    }},
    {"spar", [](cairo_t* c) { polygon(c, {{-2, 0}, {2, 0}, {2, 16}, {-2, 16}}); }},
    {"barrel", [](cairo_t* c) { box(c, -8.5, 0, 17, 9.5, 4); }},
    {"super", [](cairo_t* c) { polygon(c, {{-8.4, 0}, {8.4, 0}, {10.4, 6}, {-10.4, 6}}); }},
    {"ice", [](cairo_t* c) {
        cairo_move_to(c, -9.5, 0);
        cairo_line_to(c, 9.5, 0);
        cairo_curve_to(c, 8.5, 6, 5, 8.5, 0, 8.5);
        cairo_curve_to(c, -5, 8.5, -8.5, 6, -9.5, 0);
        cairo_close_path(c);
    }},
    {"board", [](cairo_t* c) { polygon(c, {{-4.8, 7.4}, {4.8, 7.4}, {4.8, 16}, {-4.8, 16}}); }},
    {"tower", [](cairo_t* c) { polygon(c, {{-5, 0}, {5, 0}, {3.2, 15}, {-3.2, 15}}); }},
    {"cairn", [](cairo_t* c) {
        circle(c, {0, 10.7}, 3.8);
        circle(c, {-4, 4}, 4);
        circle(c, {4, 4}, 4);
    }},
    {"float", [](cairo_t* c) { polygon(c, {{-6, 0}, {6, 0}, {8.6, 5}, {-8.6, 5}}); }},
    {"vessel", [](cairo_t* c) {
        cairo_move_to(c, -7.5, 0);
        cairo_line_to(c, 6, 0);
        cairo_curve_to(c, 8, 1.5, 9.6, 4, 10.6, 6.6);
        cairo_curve_to(c, 5, 4.8, -4, 4.6, -9.6, 5.8);
        cairo_close_path(c);
    }},
    {"lighthouse", [](cairo_t* c) { polygon(c, {{-4.2, 0}, {4.2, 0}, {2.5, 12}, {-2.5, 12}}); }},
};

constexpr Shape marks[]{
    // The charted position of a floating aid, open like on paper charts, and of a fixed one.
    {"position", [](cairo_t* c) { disc(c, {}, 2.4); }},
    {"position:edge", [](cairo_t* c) { ring(c, {}, 2.4, 1.2); }},
    {"dot", [](cairo_t* c) { disc(c, {}, 2); }},

    // Lines around a depth. The bar is stretched to the width of the digits.
    {"bar", [](cairo_t* c) {
        cairo_set_line_cap(c, CAIRO_LINE_CAP_BUTT);
        line(c, {-symbolBarLength / 2, 0}, {symbolBarLength / 2, 0}, 1);
    }},
    {"dash", [](cairo_t* c) { line(c, {0, -0.9}, {0, 0.9}, 0.9); }},

    {"super:mast", [](cairo_t* c) {
        line(c, {0, 6}, {0, 15}, 1.5);
        line(c, {-3.6, 12}, {3.6, 12}, 1.3);
    }},
    {"barrel:mast", [](cairo_t* c) { line(c, {0, 9.5}, {0, 15}, 1.4); }},
    {"stake", [](cairo_t* c) { line(c, {0, 0}, {0, 7.4}, 1.7); }},
    {"withy", [](cairo_t* c) {
        line(c, {0, 0}, {0, 16}, 1.5);
        for (const double y : {5., 8.5, 12.}) {
            line(c, {0, y}, {-4 + (y - 5) * 0.2, y + 3.6}, 1.2);
            line(c, {0, y}, {4 - (y - 5) * 0.2, y + 3.6}, 1.2);
        }
    }},
    {"lattice", [](cairo_t* c) {
        line(c, {-5.2, 0}, {-2.2, 15}, 1.4);
        line(c, {5.2, 0}, {2.2, 15}, 1.4);
        line(c, {-2.2, 15}, {2.2, 15}, 1.4);
        line(c, {-5, 1}, {3.6, 8}, 1.1);
        line(c, {5, 1}, {-3.6, 8}, 1.1);
        line(c, {-3.6, 8}, {2.2, 15}, 1.1);
        line(c, {3.6, 8}, {-2.2, 15}, 1.1);
    }},
    {"lamp:mast", [](cairo_t* c) { line(c, {0, 5}, {0, 12}, 1.4); }},
    {"lamp", [](cairo_t* c) { disc(c, {0, 14}, 2.6); }},
    {"lamp:edge", [](cairo_t* c) { ring(c, {0, 14}, 2.6, 1.1); }},

    {"staff", [](cairo_t* c) { line(c, {0, 15.2}, {0, 18}, 1.4); }},
    {"daystaff", [](cairo_t* c) { line(c, {0, 0}, {0, 7}, 1.4); }},

    // The gallery, lantern and roof of a lighthouse.
    {"lantern", [](cairo_t* c) { polygon(c, {{-2, 12}, {2, 12}, {2, 16}, {-2, 16}}); cairo_fill(c); }},
    {"lantern:edge", [](cairo_t* c) {
        line(c, {-3.9, 12}, {3.9, 12}, 1.5);
        polygon(c, {{-2, 12}, {2, 12}, {2, 16}, {-2, 16}});
        stroke(c, 1.2);
        polygon(c, {{-3, 16}, {3, 16}, {0, 19.4}});
        cairo_fill(c);
    }},

    // A flare points up here and turns to its bearing.
    {"flare", [](cairo_t* c) {
        cairo_move_to(c, 0, 0);
        cairo_line_to(c, 3.3, 12.6);
        cairo_arc(c, 0, 13.5, 3.4, -0.26, tau / 2 + 0.26);
        cairo_close_path(c);
        cairo_fill(c);
    }},
    {"flare:edge", [](cairo_t* c) {
        cairo_move_to(c, 0, 0);
        cairo_line_to(c, 3.3, 12.6);
        cairo_arc(c, 0, 13.5, 3.4, -0.26, tau / 2 + 0.26);
        cairo_close_path(c);
        stroke(c, 1);
    }},
    {"flood", [](cairo_t* c) { polygon(c, {{-6.5, 4}, {6.5, 4}, {2.2, -4}, {-2.2, -4}}); cairo_fill(c); }},
    {"flood:edge", [](cairo_t* c) {
        polygon(c, {{-6.5, 4}, {6.5, 4}, {2.2, -4}, {-2.2, -4}});
        stroke(c, 1.2);
        line(c, {-5.5, 6.6}, {5.5, 6.6}, 1.2);
    }},
    {"strip", [](cairo_t* c) { box(c, -7, -2, 14, 4, 2); cairo_fill(c); }},
    {"strip:edge", [](cairo_t* c) { box(c, -7, -2, 14, 4, 2); stroke(c, 1.2); }},

    {"chimney", [](cairo_t* c) {
        polygon(c, {{-3.2, 0}, {3.2, 0}, {1.6, 12.4}, {-1.6, 12.4}});
        stroke(c, 1.4);
        cairo_move_to(c, 0.4, 14.4);
        cairo_curve_to(c, 2.2, 16.8, 3.2, 13.6, 6.4, 16.4);
        stroke(c, 1.2);
    }},
    {"mast", [](cairo_t* c) {
        line(c, {0, 0}, {0, 17}, 1.5);
        line(c, {0, 12}, {-4.6, 0}, 1);
        line(c, {0, 12}, {4.6, 0}, 1);
    }},
    {"landmark tower", [](cairo_t* c) {
        polygon(c, {{-3.8, 0}, {3.8, 0}, {2.6, 13}, {-2.6, 13}});
        stroke(c, 1.4);
        line(c, {-4, 13}, {4, 13}, 1.6);
    }},
    {"spire", [](cairo_t* c) {
        box(c, -4.6, 0, 9.2, 5.4, 0.2);
        stroke(c, 1.4);
        polygon(c, {{-3.2, 5.4}, {3.2, 5.4}, {0, 13.6}});
        cairo_fill(c);
        line(c, {0, 13}, {0, 18}, 1.2);
        line(c, {-1.8, 16.2}, {1.8, 16.2}, 1.2);
    }},
    {"monument", [](cairo_t* c) {
        line(c, {-4.4, 0}, {4.4, 0}, 1.6);
        polygon(c, {{-2.6, 0}, {2.6, 0}, {1.5, 12.4}, {0, 15.4}, {-1.5, 12.4}});
        stroke(c, 1.4);
    }},
    {"cross", [](cairo_t* c) {
        line(c, {0, 0}, {0, 15}, 1.9);
        line(c, {-4, 10.4}, {4, 10.4}, 1.9);
    }},
    {"dome", [](cairo_t* c) {
        cairo_new_sub_path(c);
        cairo_arc(c, 0, 1.6, 6.6, 0, tau / 2);
        cairo_close_path(c);
        stroke(c, 1.4);
        line(c, {0, 8.2}, {0, 11.4}, 1.3);
    }},
    {"windmill", [](cairo_t* c) {
        polygon(c, {{-3.6, 0}, {3.6, 0}, {2, 9}, {-2, 9}});
        stroke(c, 1.4);
        line(c, {-5.4, 4.6}, {5.4, 15.4}, 1.4);
        line(c, {-5.4, 15.4}, {5.4, 4.6}, 1.4);
    }},
    {"wind turbine", [](cairo_t* c) {
        line(c, {0, 0}, {0, 11}, 1.5);
        for (const int bearing : {0, 120, 240}) {
            const double angle = bearing * tau / 360;
            line(c, {0, 11}, {7.4 * std::sin(angle), 11 + 7.4 * std::cos(angle)}, 1.3);
        }
        disc(c, {0, 11}, 1.4);
    }},
    {"landmark", [](cairo_t* c) {
        ring(c, {}, 4.4, 1.4);
        disc(c, {}, 1.4);
    }},

    {"dolphin", [](cairo_t* c) { box(c, -3.2, -3.2, 6.4, 6.4, 0.6); cairo_fill(c); }},
    {"dolphin:core", [](cairo_t* c) { box(c, -1.8, -1.8, 3.6, 3.6, 0.3); cairo_fill(c); }},

    // A dotted line around a danger, the water inside it, and the danger itself.
    {"danger:fill", [](cairo_t* c) { disc(c, {}, 8); }},
    {"danger", [](cairo_t* c) {
        for (int i = 0; i < 16; ++i) {
            disc(c, {8 * std::cos(tau * i / 16), 8 * std::sin(tau * i / 16)}, 0.8);
        }
    }},
    {"rock", [](cairo_t* c) {
        line(c, {-4.4, 0}, {4.4, 0}, 1.6);
        line(c, {0, -4.4}, {0, 4.4}, 1.6);
    }},
    {"rock:awash", [](cairo_t* c) {
        line(c, {-4.6, 0}, {4.6, 0}, 1.6);
        line(c, {0, -4.6}, {0, 4.6}, 1.6);
        for (const double x : {-2.9, 2.9}) {
            for (const double y : {-2.9, 2.9}) disc(c, {x, y}, 1.05);
        }
    }},
    {"rock:uncovers", [](cairo_t* c) {
        for (const int bearing : {0, 60, 120}) {
            const Point tip{5 * std::sin(bearing * tau / 360), 5 * std::cos(bearing * tau / 360)};
            line(c, {-tip.x, -tip.y}, tip, 1.6);
        }
    }},
    {"wreck", [](cairo_t* c) {
        line(c, {-5.6, 0}, {5.6, 0}, 1.5);
        line(c, {-3, -2.2}, {-3, 2.2}, 1.3);
        line(c, {0, -3.4}, {0, 3.4}, 1.3);
        line(c, {3, -2.2}, {3, 2.2}, 1.3);
    }},
    {"hull", [](cairo_t* c) {
        // Sunk by the stern, with the bow and masts above the water.
        line(c, {-9.4, 0}, {9.4, 0}, 1.3);
        polygon(c, {{-6.6, 0}, {6, 0}, {8.6, 6}, {-3, 2.6}});
        cairo_fill(c);
        line(c, {0.4, 3}, {-1.4, 10}, 1.4);
        line(c, {4.4, 4}, {2.8, 9.6}, 1.4);
    }},
    {"foul ground", [](cairo_t* c) {
        for (const double at : {-2.2, 2.2}) {
            line(c, {at - 1.4, -5.6}, {at + 1.4, 5.6}, 1.4);
            line(c, {-5.8, at}, {5.8, at}, 1.4);
        }
    }},
    {"floating", [](cairo_t* c) {
        line(c, {-8, -2}, {8, -2}, 1.4);
        for (const double x : {-4.6, 0., 4.6}) disc(c, {x, 0.6}, 1.9);
    }},
    {"ledge", [](cairo_t* c) {
        for (const auto& [x, y] : {Point{-4.6, -2.6}, Point{4.4, -1}, Point{-0.6, 2.4}}) {
            line(c, {x - 1.8, y - 2.4}, {x, y + 2.4}, 1.1);
            line(c, {x, y + 2.4}, {x + 1.8, y - 2.4}, 1.1);
        }
    }},
    {"turbulence", [](cairo_t* c) {
        for (const double y : {-4., 0., 4.}) {
            cairo_move_to(c, -7, y);
            cairo_curve_to(c, -4.6, y + 4, -2.4, y - 4, 0, y);
            cairo_curve_to(c, 2.4, y + 4, 4.6, y - 4, 7, y);
            stroke(c, 1.3);
        }
    }},
    {"sand waves", [](cairo_t* c) {
        cairo_move_to(c, -8, -2.4);
        for (const double x : {-8., -2.7, 2.6}) {
            cairo_line_to(c, x + 3.6, 2.6);
            cairo_line_to(c, x + 5.3, -2.4);
        }
        stroke(c, 1.3);
    }},
    {"weed", [](cairo_t* c) {
        for (const double x : {-4.2, 0., 4.2}) {
            cairo_move_to(c, x, -6);
            cairo_curve_to(c, x - 3, -2.4, x + 3, 0.8, x, x == 0 ? 6.4 : 3.6);
            stroke(c, 1.3);
        }
    }},
    {"spring", [](cairo_t* c) {
        ring(c, {0, -4}, 2.4, 1.3);
        cairo_move_to(c, 0, -1.4);
        cairo_curve_to(c, -3.4, 1.4, 3.4, 3.8, 0, 7);
        stroke(c, 1.3);
    }},
    {"snowflake", [](cairo_t* c) {
        for (const int bearing : {0, 60, 120, 180, 240, 300}) {
            const double angle = bearing * tau / 360;
            const auto at = [&](double along, double across) {
                return Point{along * std::sin(angle) + across * std::cos(angle),
                             along * std::cos(angle) - across * std::sin(angle)};
            };
            line(c, {}, at(6.6, 0), 1.2);
            line(c, at(3.4, 0), at(5.4, 1.8), 1);
            line(c, at(3.4, 0), at(5.4, -1.8), 1);
        }
    }},
    {"magnetic", [](cairo_t* c) {
        // A compass needle that points away from north.
        ring(c, {}, 6.8, 1.2);
        cairo_rotate(c, -tau / 12);
        polygon(c, {{-1.8, 0}, {1.8, 0}, {0, 5.2}});
        cairo_fill(c);
        polygon(c, {{-1.8, 0}, {1.8, 0}, {0, -5.2}});
        stroke(c, 0.9);
    }},
    {"fish stakes", [](cairo_t* c) {
        line(c, {-7.4, 0}, {7.4, 0}, 1.3);
        for (const double x : {-5.4, -1.8, 1.8, 5.4}) line(c, {x, -3.6}, {x, 3.6}, 1.3);
    }},
    {"exposed", [](cairo_t* c) { box(c, -2.4, -2.4, 4.8, 4.8, 0.5); cairo_fill(c); }},

    {"anchor", [](cairo_t* c) {
        ring(c, {0, 7}, 1.9, 1.3);
        line(c, {0, 5}, {0, -6.6}, 1.6);
        line(c, {-3.6, 3}, {3.6, 3}, 1.4);
        cairo_move_to(c, -6, -1.8);
        cairo_curve_to(c, -5, -5.4, -2.6, -6.6, 0, -6.8);
        cairo_curve_to(c, 2.6, -6.6, 5, -5.4, 6, -1.8);
        stroke(c, 1.6);
        polygon(c, {{-7, 0.6}, {-7.9, -3.6}, {-4, -2.2}});
        cairo_fill(c);
        polygon(c, {{7, 0.6}, {7.9, -3.6}, {4, -2.2}});
        cairo_fill(c);
    }},
    {"berth", [](cairo_t* c) { ring(c, {}, 6, 1.2); }},
    {"pilot", [](cairo_t* c) {
        ring(c, {}, 7, 1.3);
        polygon(c, {{-4.4, 0}, {0, 2.4}, {4.4, 0}, {0, -2.4}});
        cairo_fill(c);
    }},
    {"radar beacon", [](cairo_t* c) {
        disc(c, {}, 2);
        const double dashes[]{2.6, 1.8};
        cairo_set_dash(c, dashes, 2, 0);
        cairo_set_line_cap(c, CAIRO_LINE_CAP_BUTT);
        ring(c, {}, 7, 1.4);
    }},
    {"fog signal", [](cairo_t* c) {
        for (const double radius : {5., 8., 11.}) {
            cairo_new_sub_path(c);
            cairo_arc(c, 0, 0, radius, -0.6, 0.6);
            stroke(c, 1.3);
        }
        disc(c, {}, 1.8);
    }},

    // Signs of areas and of what is forbidden there.
    {"restricted", [](cairo_t* c) {
        ring(c, {}, 6.4, 1.3);
        line(c, {-4, -4}, {4, 4}, 1.3);
    }},
    {"no entry", [](cairo_t* c) {
        ring(c, {}, 6.4, 1.3);
        line(c, {-3.4, 0}, {3.4, 0}, 2.6);
    }},
    {"fish", [](cairo_t* c) {
        cairo_move_to(c, -6.6, 0);
        cairo_curve_to(c, -3.4, 4, 1.4, 3.6, 3.6, 0);
        cairo_curve_to(c, 1.4, -3.6, -3.4, -4, -6.6, 0);
        cairo_close_path(c);
        stroke(c, 1.3);
        polygon(c, {{3.2, 0}, {6.8, 3}, {6.8, -3}});
        cairo_fill(c);
    }},
    {"net", [](cairo_t* c) {
        box(c, -9, -5.6, 18, 11.2, 0.6);
        for (const double x : {-4.5, 0., 4.5}) {
            cairo_move_to(c, x, -5.6);
            cairo_line_to(c, x, -4);
            cairo_move_to(c, x, 5.6);
            cairo_line_to(c, x, 4);
        }
        stroke(c, 1.1);
    }},
    {"forbidden", [](cairo_t* c) { line(c, {-6.6, -6.6}, {6.6, 6.6}, 1.4); }},
    {"information", [](cairo_t* c) {
        box(c, -5, -6, 10, 12, 1.4);
        stroke(c, 1.2);
        disc(c, {0, 3.1}, 1.2);
        line(c, {0, 0.6}, {0, -3.6}, 1.7);
    }},
    {"caution", [](cairo_t* c) {
        polygon(c, {{-7.4, -5}, {7.4, -5}, {0, 8}});
        stroke(c, 1.4);
        line(c, {0, 3.4}, {0, -0.8}, 1.6);
        disc(c, {0, -3}, 1);
    }},
    {"cable", [](cairo_t* c) {
        cairo_move_to(c, -8, 0);
        cairo_curve_to(c, -5.4, 5.4, -2.6, 5.4, 0, 0);
        cairo_curve_to(c, 2.6, -5.4, 5.4, -5.4, 8, 0);
        stroke(c, 1.4);
    }},
    {"pipeline", [](cairo_t* c) {
        line(c, {-8, 0}, {3.6, 0}, 1.4);
        disc(c, {5.6, 0}, 2.2);
    }},
    {"calling point", [](cairo_t* c) {
        ring(c, {}, 6.4, 1.3);
        disc(c, {}, 1.6);
    }},
};

// Topmarks have a dark rim, so that white and yellow ones show up over water
// and land. The rim is the same figure, wider by this much on every side.
void topmark(cairo_t* c, int shape, double rim) {
    const auto solid = [&] {
        if (rim > 0) {
            cairo_fill_preserve(c);
            stroke(c, 2 * rim);
        } else {
            cairo_fill(c);
        }
    };
    const auto bar = [&](Point a, Point b, double width) { line(c, a, b, width + 2 * rim); };
    const auto cone = [&](double y, bool up) {
        const double s = up ? 1 : -1;
        polygon(c, {{-3.8, y - 3 * s}, {3.8, y - 3 * s}, {0, y + 3.4 * s}});
        solid();
    };
    const auto sphere = [&](double y) { circle(c, {0, y}, 3.4); solid(); };
    const auto diamond = [&](double y) {
        polygon(c, {{-3.8, y}, {0, y + 4.2}, {3.8, y}, {0, y - 4.2}});
        solid();
    };
    const auto plate = [&](double halfWidth, double halfHeight) {
        polygon(c, {{-halfWidth, -halfHeight}, {halfWidth, -halfHeight}, {halfWidth, halfHeight}, {-halfWidth, halfHeight}});
        solid();
    };
    const auto upright = [&](double y) { bar({-3.6, y}, {3.6, y}, 1.9); bar({0, y - 3.6}, {0, y + 3.6}, 1.9); };
    constexpr double next = 8.6; // Height of a second figure above the first.
    switch (shape) {
    case 1: case 24: cone(0, true); break;
    case 2: case 25: cone(0, false); break;
    case 3: case 26: sphere(0); break;
    case 4: sphere(0); sphere(next); break;
    case 5: plate(2.8, 3.6); break;
    case 6: plate(3.8, 2.6); break;
    case 7: bar({-3, -3}, {3, 3}, 1.9); bar({-3, 3}, {3, -3}, 1.9); break;
    case 8: upright(0); break;
    case 9: case 12: diamond(0); break;
    case 10: cone(0, true); cone(next, false); break;
    case 11: cone(0, false); cone(next, true); break;
    case 13: cone(0, true); cone(next, true); break;
    case 14: cone(0, false); cone(next, false); break;
    case 15: case 16: {
        const double s = shape == 15 ? 1 : -1;
        for (const double x : {-3.4, 0., 3.4}) bar({0, -3.6 * s}, {x, 3.6 * s}, 1.5);
        break;
    }
    case 17: polygon(c, {{0, -2.4}, {7.4, 0.8}, {0, 4}}); solid(); break;
    case 18: diamond(0); sphere(next); break;
    case 20: plate(4.6, 2.6); break;
    case 21: plate(2.6, 4.2); break;
    case 22: polygon(c, {{-4.4, -3}, {4.4, -3}, {2.4, 3}, {-2.4, 3}}); solid(); break;
    case 23: polygon(c, {{-2.4, -3}, {2.4, -3}, {4.4, 3}, {-4.4, 3}}); solid(); break;
    case 27: upright(0); upright(next); break;
    case 28: bar({0, -3.6}, {0, 3}, 2); bar({-3.6, 3}, {3.6, 3}, 2); break;
    case 29: sphere(0); cone(next, true); break;
    case 30: sphere(0); upright(next); break;
    case 31: sphere(0); diamond(next); break;
    case 32: cone(0, true); sphere(next); break;
    default: plate(3.2, 3.2); break;
    }
}

constexpr int topmarkShapes = 33;

// Colors run from top to bottom, from left to right, or down to the right.
constexpr std::pair<char, double> bandAxes[]{{'h', -90}, {'v', 0}, {'d', -45}};

// The part of a body beyond this many sixtieths of its extent along an axis.
void band(cairo_t* c, void (*body)(cairo_t*), double axis, double position) {
    cairo_save(c);
    body(c);
    cairo_rotate(c, axis * tau / 360);
    double west, south, east, north;
    cairo_path_extents(c, &west, &south, &east, &north);
    cairo_new_path(c);
    cairo_rectangle(c, std::lerp(west, east, position / bandUnits), south - 1, east - west + 1, north - south + 2);
    cairo_restore(c);
    cairo_clip(c);
}

std::string bandName(std::string_view body, char axis, unsigned position) {
    return std::format("{}:{}{}", body, axis, position);
}

SymbolLayers bodyLayers(std::string_view body, const AidColors& colors) {
    SymbolLayers result;
    const std::string name(body);
    const auto& tints = colors.tints;
    const auto bands = std::min(tints.size(), maximumBands);
    if (!tints.empty()) result.push_back({name, tints.front()});
    if (bands > 1 && colors.pattern == 6) {
        result.push_back({name + ":rim", tints[1]});
    } else if (bands > 1 && colors.pattern == 4) {
        for (unsigned quarter = 1; quarter < 4; ++quarter) {
            const auto color = bands == 2 ? (quarter == 3 ? 0 : 1) : quarter % bands;
            result.push_back({std::format("{}:q{}", body, quarter), tints[color]});
        }
    } else {
        const char axis = colors.pattern == 2 ? 'v' : colors.pattern == 3 ? 'd' : 'h';
        for (unsigned i = 1; i < bands; ++i) {
            result.push_back({bandName(body, axis, i * bandUnits / static_cast<unsigned>(bands)), tints[i]});
        }
    }
    result.push_back({name + ":edge", ink});
    return result;
}

void append(SymbolLayers& layers, std::initializer_list<SymbolLayer> more) {
    layers.insert(layers.end(), more);
}

constexpr Color paper = color(252, 251, 234);
constexpr Color lamp = color(255, 223, 52);

void floating(SymbolLayers& layers) {
    append(layers, {{"position", paper}, {"position:edge", ink}});
}

} // namespace

std::vector<SymbolDrawing> symbolDrawings() {
    std::vector<SymbolDrawing> result;
    for (const auto& body : bodies) {
        const std::string name(body.name);
        const auto path = body.paint;
        result.push_back({name, [path](cairo_t* c) { path(c); cairo_fill(c); }});
        result.push_back({name + ":edge", [path](cairo_t* c) { path(c); stroke(c, 1.4); }});
        result.push_back({name + ":rim", [path](cairo_t* c) {
            path(c);
            cairo_clip(c);
            path(c);
            stroke(c, 5);
        }});
        for (unsigned quarter = 1; quarter < 4; ++quarter) {
            result.push_back({std::format("{}:q{}", name, quarter), [path, quarter](cairo_t* c) {
                // Upper right, lower left and lower right. The first color covers the rest.
                double west, south, east, north;
                path(c);
                cairo_path_extents(c, &west, &south, &east, &north);
                cairo_new_path(c);
                const double width = (east - west) / 2, height = (north - south) / 2;
                cairo_rectangle(c, quarter == 2 ? west : west + width, quarter == 1 ? south + height : south, width, height);
                cairo_clip(c);
                path(c);
                cairo_fill(c);
            }});
        }
        for (const auto& [axis, angle] : bandAxes) {
            for (unsigned position = 1; position < bandUnits; ++position) {
                bool used = false;
                for (unsigned bands = 2; bands <= maximumBands; ++bands) used |= position % (bandUnits / bands) == 0;
                if (!used) continue;
                result.push_back({bandName(name, axis, position), [path, angle, position](cairo_t* c) {
                    band(c, path, angle, position);
                    path(c);
                    cairo_fill(c);
                }});
            }
        }
    }
    for (const auto& mark : marks) result.push_back({std::string(mark.name), mark.paint});
    for (int shape = 1; shape <= topmarkShapes; ++shape) {
        result.push_back({std::format("topmark{}", shape), [shape](cairo_t* c) { topmark(c, shape, 0); }});
        result.push_back({std::format("topmark{}:rim", shape), [shape](cairo_t* c) { topmark(c, shape, 0.9); }});
    }
    return result;
}

SymbolLayers buoySymbol(int shape, const AidColors& colors) {
    constexpr std::array<std::string_view, 9> names{"pillar", "cone", "can", "sphere", "pillar", "spar", "barrel", "super", "ice"};
    const auto name = shape > 0 && static_cast<std::size_t>(shape) < names.size() ? names[shape] : names[0];
    SymbolLayers result;
    if (name == "super" || name == "barrel") result.push_back({std::string(name) + ":mast", ink});
    std::ranges::move(bodyLayers(name, colors), std::back_inserter(result));
    floating(result);
    return result;
}

SymbolLayers beaconSymbol(int shape, const AidColors& colors) {
    SymbolLayers result;
    switch (shape) {
    case 2: result = {{"withy", ink}}; break;
    case 3: result = bodyLayers("tower", colors); break;
    case 4: result = {{"lattice", ink}}; break;
    case 6: result = bodyLayers("cairn", colors); break;
    case 7: // A buoyant beacon swings around its position.
        result = bodyLayers("spar", colors);
        floating(result);
        return result;
    default:
        result = {{"stake", ink}};
        std::ranges::move(bodyLayers("board", colors), std::back_inserter(result));
        break;
    }
    result.push_back({"dot", ink, {}, 0.9});
    return result;
}

SymbolLayers lightFloatSymbol(const AidColors& colors) {
    SymbolLayers result{{"lamp:mast", ink}, {"lamp", lamp}, {"lamp:edge", ink}};
    std::ranges::move(bodyLayers("float", colors), std::back_inserter(result));
    floating(result);
    return result;
}

SymbolLayers lightVesselSymbol(const AidColors& colors) {
    SymbolLayers result{{"lamp:mast", ink}, {"lamp", lamp}, {"lamp:edge", ink}};
    std::ranges::move(bodyLayers("vessel", colors), std::back_inserter(result));
    floating(result);
    return result;
}

SymbolLayers topmarkSymbol(int shape, const AidColors& colors, bool attached) {
    // An attached topmark sits above the body of a buoy or beacon.
    const Point at{0, attached ? 21.0 : 10.0};
    const auto name = std::format("topmark{}", shape > 0 && shape <= topmarkShapes ? shape : topmarkShapes);
    return {{attached ? "staff" : "daystaff", ink}, {name + ":rim", ink, at},
            {name, colors.tints.empty() ? ink : colors.tints.front(), at}};
}

SymbolLayers lighthouseSymbol(const AidColors& colors) {
    auto result = bodyLayers("lighthouse", colors.tints.empty() ? AidColors{{paper}, 0} : colors);
    append(result, {{"lantern", lamp}, {"lantern:edge", ink}});
    return result;
}

SymbolLayers landmarkSymbol(int category) {
    const auto name = [&]() -> std::string {
        switch (category) {
        case 1: return "cairn:edge";
        case 3: case 6: return "chimney";
        case 5: case 7: return "mast";
        case 9: case 10: case 12: case 13: return "monument";
        case 14: return "cross";
        case 15: return "dome";
        case 17: return "landmark tower";
        case 18: return "windmill";
        case 19: return "wind turbine";
        case 20: return "spire";
        default: return "landmark";
        }
    }();
    return {{name, ink}};
}

SymbolLayers lightSymbol(LightKind kind, std::uint32_t tint, double bearing) {
    switch (kind) {
    case LightKind::flood: return {{"flood", tint}, {"flood:edge", ink}};
    case LightKind::strip: return {{"strip", tint}, {"strip:edge", ink}};
    case LightKind::flare: break;
    }
    return {{"flare", tint, {}, 1, bearing}, {"flare:edge", ink, {}, 1, bearing}, {"dot", ink, {}, 0.8}};
}

SymbolLayers mooringSymbol(int category) {
    if (category == 1 || category == 2) return {{"dolphin", ink}, {"dolphin:core", color(225, 184, 116)}};
    return {{"dot", ink}};
}

SymbolLayers isletSymbol() { return {{"position", landFill, {}, 1.6}, {"position:edge", ink, {}, 1.6}}; }

SymbolLayers hazardSymbol(Hazard hazard, int waterLevel, int category, std::uint32_t water) {
    const bool exposed = waterLevel == 1 || waterLevel == 2;
    SymbolLayers danger;
    if (water) danger.push_back({"danger:fill", water});
    danger.push_back({"danger", ink});
    switch (hazard) {
    case Hazard::rock:
        if (exposed) return isletSymbol();
        if (waterLevel == 4) return {{"rock:uncovers", ink}};
        if (waterLevel == 5) return {{"rock:awash", ink}};
        danger.push_back({"rock", ink});
        return danger;
    case Hazard::wreck:
        if (exposed || category == 4 || category == 5) return {{"hull", ink}};
        if (category == 3) { // Remains spread over the ground.
            danger.push_back({"foul ground", ink});
            return danger;
        }
        // A wreck that is called harmless is a danger all the same in shoal water.
        if (category != 1 || water) {
            danger.push_back({"wreck", ink});
            return danger;
        }
        return {{"wreck", ink}};
    case Hazard::obstruction: break;
    }
    constexpr int foulGround = 7, iceBoom = 8, boom = 10, floating = 7;
    if (exposed) {
        danger.push_back({"exposed", ink});
    } else if (waterLevel == floating || category == iceBoom || category == boom) {
        return {{"floating", ink}};
    } else if (category == foulGround) {
        // Safe to pass, but not to anchor, unless its own depth is shoal.
        if (!water) danger.clear();
        danger.push_back({"foul ground", ink});
    }
    return danger;
}

SymbolLayers signRow(std::span<const Sign> signs) {
    constexpr double pitch = 18;
    SymbolLayers result;
    for (std::size_t i = 0; i < signs.size(); ++i) {
        const Point at{(static_cast<double>(i) - (static_cast<double>(signs.size()) - 1) / 2) * pitch, 0};
        const auto add = [&](std::string_view name, Color tint, double scale = 1) {
            result.push_back({std::string(name), tint, at, scale});
        };
        switch (signs[i]) {
        case Sign::noEntry: add("no entry", purple); break;
        case Sign::noAnchoring: add("anchor", purple, 0.8); add("forbidden", purple); break;
        case Sign::noFishing: add("fish", purple); add("forbidden", purple); break;
        case Sign::restricted: add("restricted", purple); break;
        case Sign::information: add("information", purple); break;
        case Sign::caution: add("caution", purple); break;
        case Sign::anchorage: add("anchor", purple); break;
        case Sign::cable: add("cable", purple); break;
        case Sign::pipeline: add("pipeline", purple); break;
        case Sign::fishing: add("fish", purple); break;
        case Sign::fishStakes: add("fish stakes", ink); break;
        case Sign::marineFarm: add("net", ink); add("fish", ink, 0.7); break;
        case Sign::callingPoint: add("calling point", purple); break;
        case Sign::ledge: add("ledge", color(112, 92, 36)); break;
        case Sign::turbulence: add("turbulence", ink); break;
        case Sign::sandWaves: add("sand waves", ink); break;
        case Sign::weed: add("weed", ink); break;
        case Sign::spring: add("spring", ink); break;
        case Sign::floating: add("floating", ink); break;
        case Sign::ice: add("snowflake", purple); break;
        case Sign::magneticAnomaly: add("magnetic", purple); break;
        }
    }
    return result;
}

SymbolLayers anchorSymbol() { return {{"anchor", purple}}; }
SymbolLayers berthSymbol() { return {{"berth", purple}}; }
SymbolLayers pilotSymbol() { return {{"pilot", purple}}; }
SymbolLayers radarBeaconSymbol() { return {{"radar beacon", purple}}; }
SymbolLayers fogSignalSymbol() { return {{"fog signal", purple}}; }

} // namespace basic_enc_detail

} // namespace chart
