#pragma once
#include "../../ui_widgets/setup_controls.hpp"

namespace chart::app::setup {
// A small, self-contained travel poster. Draw in a 400-unit viewbox so the
// artwork follows the display scale and can share the night palette.
inline void seascape(widgets::SetupControls &ui, Bounds area, bool night, bool dusk) {
    const double sx = (area.east - area.west) / 400, sy = (area.north - area.south) / 400;
    auto at = [&](double x, double y) { return Point{area.west + x * sx, area.south + y * sy}; };
    auto tint = [&](unsigned c) {
        if (night) {
            auto light = ((c & 255) + 2 * ((c >> 8) & 255) + ((c >> 16) & 255)) / 4;
            return ui.blend(ui.bg, ui.ink, light * 76 / 255);
        }
        return dusk ? ui.blend(ui.bg, c, 55) : c;
    };
    auto shape = [&](unsigned c, std::vector<Point> pts) {
        for (auto &p : pts)
            p = at(p.x, p.y);
        ui.paint.add(OverlayScreenPath{std::move(pts), true}, {0, tint(c), 0}, 2);
    };
    auto rect = [&](unsigned c, double x, double y, double width, double height, double radius = 0.) {
        auto a = at(x, y), b = at(x + width, y + height);
        ui.paint.box({a.x, a.y, b.x, b.y}, {0, tint(c), 0}, 2, radius * sx);
    };
    auto line = [&](unsigned c, std::vector<Point> pts, double width = 1.5) {
        for (auto &p : pts)
            p = at(p.x, p.y);
        ui.paint.add(OverlayScreenPath{std::move(pts), false}, {tint(c), 0, width * sx}, 2);
    };
    const auto deep = color(11, 39, 63), sky = color(25, 78, 108), mist = color(92, 174, 182),
               gold = color(255, 181, 107), sun = color(255, 220, 145), coral = color(250, 100, 68),
               foam = color(255, 247, 216), shade = color(173, 218, 212), sea = color(25, 143, 156),
               teal = color(17, 90, 113), surf = color(87, 215, 200);
    rect(sky, 0, 0, 400, 400, 17);
    for (int i = 0; i < 42; ++i) {
        auto c = i < 23 ? ui.blend(sky, mist, i * 100 / 23) : ui.blend(mist, gold, (i - 23) * 100 / 18);
        rect(c, 13 > i * 5 ? 2 : 0, 9 + i * 5, i * 5 < 13 ? 396 : 400, 5.5);
    }
    // Sun and streaks of cloud.
    ui.paint.add(OverlayScreenPath{widgets::circle(at(287, 173), std::min(56 * sx, 52 * sy), 72), true},
                 {0, tint(sun), 0}, 2);
    for (auto [x, y, len] : {std::array{22, 90, 71}, {53, 85, 29}, {275, 98, 54}, {304, 94, 62},
                             {331, 143, 69}, {229, 165, 51}, {270, 182, 54}, {0, 149, 99}, {25, 154, 29}})
        rect(y < 130 ? shade : gold, x, y, len, 3, 1.5);
    for (auto [x, y] : {Point{260, 71}, {291, 58}, {87, 115}})
        line(deep, {{x - 10, y - 3}, {x - 4, y - 2}, {x, y + 2}, {x + 4, y - 3}, {x + 10, y - 5}}, 2);
    shape(color(77, 126, 143), {{0, 169}, {44, 183}, {96, 173}, {141, 193}, {177, 202}, {257, 216},
                                {320, 202}, {370, 169}, {400, 165}, {400, 222}, {0, 222}});
    shape(teal, {{0, 187}, {55, 188}, {86, 199}, {103, 197}, {135, 206}, {204, 222}, {0, 222}});
    // Lighthouse and rocky headland.
    shape(foam, {{359, 153}, {369, 153}, {374, 195}, {354, 195}});
    shape(coral, {{358, 162}, {370, 162}, {371, 172}, {357, 172}});
    rect(deep, 355, 151, 18, 4);
    rect(deep, 358, 141, 12, 10);
    rect(sun, 360, 143, 8, 6);
    shape(coral, {{355, 141}, {364, 134}, {373, 141}});
    shape(deep, {{292, 222}, {327, 207}, {338, 195}, {359, 186}, {369, 187}, {385, 176},
                 {400, 179}, {400, 226}});
    rect(sea, 0, 222, 400, 142);
    rect(teal, 0, 300, 400, 100, 17);
    for (int i = 0; i < 23; ++i) {
        double length = 10 + (i * 37 % 69);
        rect(i % 3 ? sun : gold, 282 - length / 2 + i * 29 % 25, 223 + i * 3.6, length, 2.2, 1);
    }
    shape(teal, {{0, 260}, {37, 271}, {115, 283}, {226, 306}, {286, 298}, {364, 268},
                 {400, 264}, {400, 349}, {0, 349}});
    // Hull, rigging and sails.
    line(deep, {{72, 279}, {169, 46}, {277, 269}});
    rect(deep, 167, 42, 4, 229);
    shape(coral, {{167, 43}, {143, 48}, {167, 53}});
    shape(foam, {{162, 58}, {162, 247}, {61, 251}, {70, 216}, {85, 177}, {104, 141}, {133, 95}});
    shape(shade, {{162, 58}, {162, 247}, {61, 251}, {139, 223}, {151, 172}});
    shape(gold, {{70, 216}, {76, 199}, {145, 197}, {142, 211}});
    shape(foam, {{176, 74}, {264, 252}, {184, 240}, {189, 191}, {185, 132}});
    shape(shade, {{176, 74}, {264, 252}, {184, 240}, {241, 237}});
    line(deep, {{56, 254}, {169, 250}}, 3);
    shape(foam, {{109, 277}, {121, 260}, {191, 260}, {218, 273}});
    for (int i = 0; i < 4; ++i)
        rect(deep, 126 + 18 * i, 264, 14, 6, 1);
    shape(deep, {{49, 274}, {196, 273}, {293, 261}, {257, 301}, {114, 309}, {61, 296}});
    shape(foam, {{49, 274}, {196, 273}, {293, 261}, {287, 268}, {194, 278}, {52, 280}});
    shape(coral, {{57, 288}, {193, 289}, {279, 277}, {270, 288}, {183, 298}, {64, 295}});
    for (int i = 0; i < 5; ++i)
        rect(foam, 93 + 19 * i, 282, 4, 4, 2);
    // Bow wave and alternating bands of foreground swell.
    shape(surf, {{0, 288}, {69, 298}, {32, 294}, {136, 303}, {220, 299}, {279, 286}, {262, 294},
                 {313, 282}, {259, 307}, {156, 322}, {0, 308}});
    shape(foam, {{21, 299}, {107, 307}, {198, 306}, {259, 294}, {224, 307}, {118, 314}});
    shape(sea, {{0, 308}, {132, 324}, {238, 315}, {335, 285}, {400, 289}, {400, 309}, {292, 322},
                {193, 345}, {87, 341}, {0, 324}});
    shape(deep, {{0, 332}, {127, 354}, {227, 341}, {336, 316}, {400, 321}, {400, 375}, {0, 375}});
    rect(deep, 0, 353, 400, 47, 17);
    for (auto [x, y, len] : {std::array{12, 233, 51}, {37, 245, 28}, {319, 257, 55}, {302, 307, 36},
                             {346, 301, 40}, {17, 322, 63}, {117, 335, 75}, {215, 329, 29}, {285, 354, 72},
                             {46, 364, 88}, {112, 374, 38}, {258, 361, 49}, {172, 385, 29}})
        rect(y > 350 ? teal : surf, x, y, len, 3, 1.5);
}
} // namespace chart::app::setup
