/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/regional_relief_grid.hpp"

#include <array>
#include <iostream>
#include <stdexcept>

namespace {

using namespace chart::regional_detail;

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void emodnetChecksRequestedLattice() {
    const auto window = emodnetWindow({-70.6, 10.9, -69.5, 11.5}, {-70.5, 11., -59.5, 19.});
    check(window.longitude.first == 0 && window.latitude.first == 0 && window.longitude.stride == 4,
          "EMODnet should clip a padded crop to its native origin");
    constexpr double step = 4. / 960;
    const std::array transform{-70.5015625, step, 0., 11.506770833333, 0., -step};
    check(window.matches(242, 122, transform), "EMODnet rejected the expected padded strided crop");
    check(!window.matches(241, 122, transform), "EMODnet accepted the wrong width");
    auto shifted = transform;
    shifted[0] += step;
    check(!window.matches(242, 122, shifted), "EMODnet accepted an adjacent crop with identical dimensions");
    auto corrupt = transform;
    corrupt[5] /= 2;
    check(!window.matches(242, 122, corrupt), "EMODnet accepted the wrong sampling interval");
}

void chsChecksNativeAndScaledWindows() {
    const auto native = chsWindow({-13'720'100, 6'316'000, -13'701'000, 6'335'000}, chsOverview);
    const std::array transform{-13'720'133.92599478, 152.78970935711266, 0., 6'335'000.02299928,
                               0., -152.96205582449423};
    check(!native.scaled() && native.matches(125, 124, transform), "CHS rejected the native Vancouver WCS lattice");
    auto partial = transform;
    partial[0] += 16 * partial[1];
    partial[3] += 3 * partial[5];
    check(native.matches(86, 108, partial), "CHS rejected an aligned partial window within the request");
    auto unrelated = transform;
    unrelated[0] += 900 * unrelated[1];
    check(!native.matches(125, 124, unrelated), "CHS accepted a disjoint WCS window");
    auto offGrid = transform;
    offGrid[0] += offGrid[1] * 0.25;
    check(!native.matches(125, 124, offGrid), "CHS accepted a shifted native lattice");

    const auto scaled = chsWindow({-13'800'000, 6'260'000, -13'600'000, 6'440'000}, chsOverview);
    const std::array scaledTransform{-13'800'119.338843226, 780.65992124646436, 0., 6'440'161.436378618,
                                     0., -702.66944394376333};
    check(scaled.scaled() && scaled.matches(256, 256, scaledTransform),
          "CHS rejected the scaled native-edge-aligned window");
    check(!scaled.matches(255, 256, scaledTransform), "CHS accepted a truncated scaled window");
}

void linzSamplesOutputCentresAtSheetEdges() {
    const auto west = linzOutputRange(-0.25, 2.5, 8, 0, 6);
    const auto east = linzOutputRange(-0.25, 2.5, 8, 6, 10);
    check(west.first == 0 && west.count == 2 && east.first == 2 && east.count == 4,
          "A LINZ centre on the shared edge must belong to exactly one sheet");
    check(linzSourceCell(-0.25, 2.5, 2, 6, 10, 10) == 0, "LINZ snapped the edge centre to the wrong native cell");
    check(linzSourceCell(-0.25, 2.5, 3, 6, 10, 10) == 2, "LINZ stretched the clipped native sample window");
    check(linzSourceCell(-0.25, 2.5, 4, 6, 10, 5) == 2, "LINZ misplaced an overview sample at the same centre");
}

} // namespace

int main() {
    try {
        emodnetChecksRequestedLattice();
        chsChecksNativeAndScaledWindows();
        linzSamplesOutputCentresAtSheetEdges();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
