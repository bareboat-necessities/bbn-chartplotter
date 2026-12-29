/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

namespace chart::route {

enum class Hull { sail, motor, catamaran };
inline constexpr std::array hulls{Hull::sail, Hull::motor, Hull::catamaran};

// What a routing profile needs, in metres and knots. The boat form shows the
// dimensions and the speed. The margins in between have a page of their own.
enum BoatField : std::size_t {
    length, beam, draft, airDraft,
    underKeel, overhead, lateral, turn, position, chartPosition, chartDepth, chartHeight, squat, motion, crossTrack,
    speed, boatFields
};
using BoatValues = std::array<std::optional<double>, boatFields>;

// A starting point for whatever the skipper leaves out, from the usual
// proportions of production boats. Draft and air draft lean high: too much
// costs a detour, too little costs the keel or the mast.
inline std::optional<double> estimate(Hull hull, std::optional<double> loa, BoatField field) {
    switch (field) {
    case underKeel: return .5;
    case overhead: return 1;
    case lateral: return 2;
    case turn: return 0; // Guidance cannot follow rounded turns.
    // The planner widens this to the accuracy of the fix.
    case position:
    case chartPosition: return 5;
    case chartDepth:
    case chartHeight:
    case motion: return .2;
    case squat: return .1;
    case crossTrack: return 10;
    default: break;
    }
    if (!loa || !(*loa > 0) || field == length || field >= boatFields) return {};
    const double l = *loa;
    const bool sail = hull == Hull::sail, motor = hull == Hull::motor;
    const auto nearest = [](double value, double step) { return std::round(value / step) * step; };
    const auto up = [](double value) { return std::ceil(value * 10 - 1e-6) / 10; };
    switch (field) {
    // Boatbuilders' rule for one hull: length to the power of 2/3, plus one, in feet.
    case beam: return nearest(hull == Hull::catamaran ? .5 * l + .8 : .3048 * (std::cbrt(l * l / .09290304) + 1), .1);
    case draft: return up(sail ? .15 * l + .5 : motor ? .08 * l + .4 : .1 * l + .1);
    case airDraft: return up(sail ? 1.5 * l + 1 : motor ? .4 * l + 1 : 1.5 * l + 1.5);
    default: return std::max(1., nearest((sail ? 1.8 : motor ? 3. : 2.2) * std::sqrt(l), .5));
    }
}

// Saved numbers do not say where they came from. The hull whose estimates agree
// with most of them is the likely one, and the known type settles a tie.
inline Hull likelyHull(const BoatValues &values, Hull known = Hull::sail) {
    const auto agreeing = [&](Hull hull) {
        int same = 0;
        for (auto field : {beam, draft, airDraft, speed}) {
            const auto guess = estimate(hull, values[length], field);
            same += values[field] && guess && std::abs(*values[field] - *guess) < 1e-6;
        }
        return same;
    };
    auto best = known;
    for (auto hull : hulls)
        if (agreeing(hull) > agreeing(best))
            best = hull;
    return best;
}

} // namespace chart::route
