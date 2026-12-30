#pragma once
#include "water.hpp"
#include <limits>

namespace chart_api::chart::routing {
// Finds a short passage with few turns on charted water, or what the mode of the
// request prefers. Maps with cells of three sizes keep the search small. Every
// proposal needs a full check against the charts. What that rejects is closed for
// the next one.
class Planner {
public:
    using Path = std::vector<GeoPosition>;

    // Search between consecutive points. A sketch ignores rules that somebody
    // has to look into.
    Planner(Queries &, const RoutingRequest &, Path points, std::stop_token, bool sketch = false);

    // Regions near the poles have no maps.
    bool usable() const { return wide.usable() && coarse.usable() && fine.usable(); }
    // Whether the maps show open water all along the straight legs, or only a
    // span in the way that is lower than another one of the same bridge.
    bool direct();
    // Whether that is the case for one of them.
    bool underLowerSpan() const;
    // The next proposal through all points, if there is one. The search gives up
    // where it could only find legs that are longer than a limit in metres.
    bool propose(Path &, double longest = std::numeric_limits<double>::infinity());
    // Keep clear of what a check of the last proposal has found. False if
    // that cannot lead to another proposal.
    bool learn(std::span<const Conflict>);
    // Something closed for a while.
    struct Closure {
        const ChartShapes::Shape *shape{};
        size_t bars{};
    };
    // Close a bridge or a lock on the last proposal. Nothing if the maps do not
    // have it.
    std::optional<Closure> close(const FeatureId &);
    // Close the water on a line from shore to shore.
    std::optional<Closure> close(std::span<const GeoPosition> line);
    void open(const Closure &);
    // Lines across a passage that force the next proposal to go another way
    // around an island or a shoal, the most promising first.
    std::vector<Path> gates(const Path &);
    // A few places in open water, the closest ones first. A closed basin is
    // left out.
    Path nearby(GeoPosition, double farthest);

    size_t expansions() const { return expanded; }
    // Legs that were tested on the maps.
    size_t legs() const { return priced; }

private:
    using Cell = WaterMap::Cell;
    class Front;
    struct Exits;
    struct Rest;
    // A way over the fine map between two open cells of the coarse one, and what
    // it costs from the start of the leg to its end.
    struct Gap {
        Cell from;
        float cost{};
        Path way;
    };

    // Between the longitudes of the charts and those of the maps, which go on
    // beyond 180 degrees.
    GeoPosition local(GeoPosition) const;
    GeoPosition world(GeoPosition) const;
    void refresh(const ChartShapes::Shape &);

    // Extra price of a metre at this distance from a danger, and outside the
    // channels or in an area with rules.
    double danger(double metres) const;
    double extra(const WaterMap::Look &l) const { return (l.avoided ? regulated : 0.) + (l.channel ? 0. : outside); }
    // How much a current slows down a leg, at least one.
    double current(GeoPosition, GeoPosition) const;
    double finePrice(const WaterMap::Look &) const;
    double coarsePrice(const WaterMap::Look &) const;
    bool required(GeoPosition) const;
    // Neither finishes a sum that exceeds the limit.
    double piece(GeoPosition, GeoPosition, double limit = std::numeric_limits<double>::infinity());
    double cost(GeoPosition, GeoPosition, double limit = std::numeric_limits<double>::infinity());
    double turn(GeoPosition, GeoPosition, GeoPosition) const;
    // Metres to the first obstacle in a direction, or the limit.
    double free(GeoPosition, double east, double north, double limit);
    std::optional<Cell> opening(GeoPosition);
    int outermost() const;
    // The cell of the fine map with enough room that stands for one of the
    // coarse map, closest to its middle.
    std::optional<Cell> anchor(Cell);
    Exits exits(GeoPosition, std::optional<GeoPosition> other = {});
    // Whether a way over the maps leads this far from a position.
    bool leaves(GeoPosition, double distance);
    bool leg(GeoPosition, GeoPosition, Path &, double longest);
    bool rough(GeoPosition, GeoPosition, const std::function<double(Cell)> &ahead, Path &, double longest);
    double prove(Front &, Cell);
    std::vector<Cell> sever(Front &, const GeoBounds &);
    bool refine(Path &);
    Path tighten(const Path &);

    std::stop_token stop;
    // On the maps, and as they were given.
    Path points, given;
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
    // The first tells about how far the rest of a way is. The next one finds the
    // way, and the last one looks at narrow parts.
    WaterMap wide, coarse, fine;
    double turningRadius{}, comfort{};
    // What a waypoint costs in metres, and the extra price of a metre close to a
    // danger, in an area with rules and outside the channels.
    double corner{}, near{}, regulated{}, outside{};
    // Keep away from every danger, not only by the usual distance.
    bool clearance{};
    // East and north, in relation to the speed of the vessel.
    std::array<double, 2> stream{};
    size_t expanded{}, priced{};
    std::map<std::string, int> seen;
    // By the cells to which they lead.
    std::map<std::pair<int, int>, Gap> gaps;
    std::map<std::pair<int, int>, std::optional<Cell>> anchors;
};
} // namespace chart_api::chart::routing
