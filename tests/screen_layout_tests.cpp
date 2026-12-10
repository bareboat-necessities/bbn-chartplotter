/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "render/screen_layout.hpp"

#include <array>
#include <iostream>

int main() {
    using namespace chart;
    const Bounds screen{-100, -100, 100, 100};
    const std::array overlays{Bounds{14, 14, 25, 25}};
    ScreenLayout layout(screen, overlays);
    const Bounds label{-5, -5, 5, 5};
    if (!layout.place(label, {0, 0}, LayoutKind::aid) ||
        !layout.place(label, {0, 0}, LayoutKind::aid) ||
        layout.place(label, {1, 1}, LayoutKind::sounding) ||
        layout.place(overlays.front(), {20, 20}, LayoutKind::symbol)) {
        std::cerr << "Shared layout should preserve aids and reserve their and the overlay's screen area\n";
        return 1;
    }
    const auto placed = layout.place(label, {0, 0}, LayoutKind::name, true);
    if (!placed || placed->y <= 0) {
        std::cerr << "Movable labels should be placed clear of previously accepted marks\n";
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
}
