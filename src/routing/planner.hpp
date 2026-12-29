#pragma once
#include "water.hpp"
#include <limits>

namespace chart_api::chart::routing {
// Finds a short passage with few turns on charted water. Maps with cells of three
// sizes keep the search small. Every proposal needs a full check against the
// charts. What that rejects is closed for the next one.
class Planner {
public:
    using Path = std::vector<GeoPosition>;
    enum class Outcome { found, unreachable, unsettled };

    // Search between consecutive points.
    Planner(Queries &, const RoutingRequest &, Path points, std::stop_token);

    // Regions near the poles and across the date line have no maps.
    bool usable() const { return wide.usable() && coarse.usable() && fine.usable(); }
    // Whether the maps show open water all along the straight legs, or only a
    // span in the way that is lower than another one of the same bridge.
    bool direct();
    // The next proposal through all points. Unreachable if the charted water
    // ends before some point, and unsettled if the search gave up.
    Outcome propose(Path &);
    // Keep clear of what a check of the last proposal has found. False if
    // that cannot lead to another proposal.
    bool learn(std::span<const Conflict>);
    // A few places in open water, the closest ones first. A closed basin is
    // left out.
    Path nearby(GeoPosition, double farthest);

    size_t expansions() const { return expanded; }
    // Legs that were tested on the maps.
    size_t legs() const { return priced; }

private:
    using Cell = WaterMap::Cell;
    struct Exits;
    struct Lane;
    // How to look for the way over the coarse map: along open water that the
    // wide map shows, anywhere, or also through cells that are partly open.
    enum class Reach { lane, open, hopeful };

    double finePrice(const WaterMap::Look &) const;
    double coarsePrice(const WaterMap::Look &, bool hopeful) const;
    bool required(GeoPosition) const;
    // Neither finishes a sum that exceeds the limit.
    double piece(GeoPosition, GeoPosition, double limit = std::numeric_limits<double>::infinity());
    double cost(GeoPosition, GeoPosition, double limit = std::numeric_limits<double>::infinity());
    double turn(GeoPosition, GeoPosition, GeoPosition) const;
    std::optional<Cell> opening(GeoPosition);
    Exits exits(GeoPosition, std::optional<GeoPosition> other = {});
    // Whether a way over the maps leads this far from a position.
    bool leaves(GeoPosition, double distance);
    Outcome leg(GeoPosition, GeoPosition, Path &);
    double lane(GeoPosition, GeoPosition, bool hopeful, Lane &);
    double rough(GeoPosition, GeoPosition, Lane &, bool hopeful, Path &);
    bool shorter(GeoPosition, GeoPosition, Lane &, double limit);
    bool refine(Path &);
    Path tighten(const Path &);

    std::stop_token stop;
    Path points;
    // Half the width of the passage on a straight leg.
    double narrow{};
    // Cells of the coarse map in metres.
    double size{};
    // Most cells in one search.
    size_t budget{};
    size_t within(size_t limit) const { return std::min(limit, budget); }
    // Search without a guess of the distance ahead.
    bool dijkstra{};
    GeoBounds region;
    ChartShapes shapes;
    // The first shows the way around whole islands. The next follows it closely
    // and the last one looks at narrow parts.
    WaterMap wide, coarse, fine;
    double turningRadius{}, comfort{};
    // What a waypoint costs in metres, and the extra price of a metre close to a
    // danger or in an area with rules.
    double corner{}, close{}, regulated{};
    size_t expanded{}, priced{};
    std::map<std::string, int> seen;
};
} // namespace chart_api::chart::routing
