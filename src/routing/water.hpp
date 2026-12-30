#pragma once
#include "internal.hpp"
#include "raster.hpp"
#include <cstdint>
#include <deque>
#include <memory>

namespace chart_api::chart::routing {
// Charted shapes along a passage, judged for one vessel. Each is read once, when
// a map first needs the area around it, and stays in memory.
class ChartShapes {
public:
    enum class Kind { depth, survey, structure, rule, channel };
    struct Shape {
        Kind kind;
        // Decides where charts overlap. Larger scales have lower values.
        std::uint8_t scale;
        bool passable;
        Outline outline;
        // Cells to add around a shape that a check of the route has rejected.
        int around{};
    };
    static constexpr std::uint8_t uncharted = 255;

    // Read the charts of a region in tiles of about the given size. An area
    // around one of the points cannot be avoided. The longitudes of the region
    // continue beyond 180 degrees, and those of all shapes with them. A sketch
    // ignores rules that somebody has to look into.
    ChartShapes(Queries &, const RoutingRequest &, std::span<const GeoPosition> points, const GeoBounds &region,
                double tileMetres, bool sketch, std::stop_token);
    // Every shape that meets a box. Empty if the charts could not be read.
    std::optional<std::vector<const Shape *>> near(const OGREnvelope &);
    // Whether a line passes under a span that is closed because the bridge has a
    // higher one.
    bool underLowerSpan(GeoPosition, GeoPosition) const;
    const RoutingProfile &profile() const { return vessel; }
    std::stop_token stopping() const { return stop; }
    // Something that a check of the route has rejected. Charts of a larger
    // scale than the given rank stay in force.
    const Shape *reject(std::span<const std::uint8_t> wkb, std::uint8_t scale, int around);
    // The same for a bridge or a lock that somebody has confirmed as open.
    const Shape *reject(const FeatureId &);
    void withdraw(const Shape *);
    static std::uint8_t rank(const Source &);

private:
    // A structure that others around it can open or replace.
    struct Span {
        Feature feature;
        OGREnvelope box;
        // Degrees between the chart and the region.
        double shift{};
        // Something closes it for the vessel.
        bool blocked{};
        bool drawn{};
    };
    bool read(const OGREnvelope &);
    void add(Shape);
    void close(Span &);
    // Every place of something with these bounds in the region.
    std::vector<double> shifts(const OGREnvelope &) const;

    std::optional<Outlines> outlines;
    RoutingProfile vessel;
    OGREnvelope region;
    bool preferHigherSpan{}, preferChannels{}, sketch{};
    std::stop_token stop;
    double tile{};
    std::vector<GeoPosition> ends;
    std::deque<Shape> shapes;
    std::deque<Span> spans, fairways, overheads;
    std::vector<OGREnvelope> lower;
    // Bridges and locks that somebody has confirmed as open.
    std::vector<FeatureId> open;
    std::vector<std::pair<FeatureId, std::vector<std::uint8_t>>> confirmed;
    std::set<std::pair<int, int>> loaded;
    std::map<std::pair<int, int>, std::vector<const Shape *>> tiles;
    // Too large to list in every tile, or added by a check of the route.
    std::vector<const Shape *> others;
};

// Charted water on a grid in degrees, drawn in blocks as a search reaches them.
// The largest scale chart decides each cell. It suggests where to go and never
// replaces a survey.
class WaterMap {
public:
    struct Cell {
        int x{}, y{};
        bool operator==(const Cell &) const = default;
    };
    struct Style {
        // Cells along a block, a power of two.
        int side{256};
        // Cells up to which the distance to a danger is known.
        int reach{16};
        // Find the cells that could hold some water.
        bool hopeful{};
        // A channel counts in every cell that it touches, and a rule only in
        // those that lie inside its area as a whole.
        bool generous{};
    };

    // Cells of about the given size over a region.
    WaterMap(ChartShapes &, const GeoBounds &region, double metres, Style style);

    // The region can be drawn, and no part of it has failed so far.
    bool usable() const { return grid.columns > 0 && !failed; }
    double cellMetres() const { return size; }
    int columns() const { return grid.columns; }
    int rows() const { return grid.rows; }
    bool contains(Cell c) const { return c.x >= 0 && c.y >= 0 && c.x < grid.columns && c.y < grid.rows; }
    Cell cell(GeoPosition p) const {
        return {int(std::floor((p.longitude - grid.west) / grid.dx)), int(std::floor((p.latitude - grid.south) / grid.dy))};
    }
    GeoPosition centre(Cell c) const { return {grid.south + (c.y + .5) * grid.dy, grid.west + (c.x + .5) * grid.dx}; }
    // Width of the cells of a row in metres.
    double east(int row) const { return widths[size_t(row)]; }
    size_t blockCount() const { return blocks.size(); }
    int blockSide() const { return style.side; }
    unsigned within(Cell c) const {
        return ((unsigned(c.y) & (style.side - 1)) << shift) + (unsigned(c.x) & (style.side - 1));
    }
    size_t blockOf(Cell c) const { return size_t(unsigned(c.y) >> shift) * across + (unsigned(c.x) >> shift); }
    int reach() const { return style.reach; }

    struct Look {
        bool open{};
        // Not open in its middle, but an edge of something runs through it.
        bool mixed{};
        bool avoided{};
        bool channel{};
        // Cells from this one to the nearest that something closed touches.
        float room{};
    };
    Look look(Cell);
    // Bar cells that turned out to have no way through, or the step between two
    // neighbours whose waters do not meet.
    void bar(Cell c) { bar(c, c); }
    void bar(Cell, Cell);
    bool apart(Cell, Cell) const;
    size_t bars() const { return barred.size(); }
    // Open all but the first ones again.
    void unbar(size_t kept);
    // Draw the surroundings of a shape again.
    void refresh(const OGREnvelope &, int around);

private:
    static constexpr int third = 3;
    struct Block {
        std::vector<std::uint8_t> state, room;
    };
    std::unique_ptr<Block> draw(int column, int row);

    ChartShapes &shapes;
    Style style;
    int shift{};
    Raster grid;
    double size{};
    int across{};
    bool failed{};
    std::vector<double> widths;
    std::vector<std::unique_ptr<Block>> blocks;
    // Twice the same for a whole cell.
    std::vector<std::pair<Cell, Cell>> barred;
    std::set<std::array<int, 4>> steps;
};
} // namespace chart_api::chart::routing
