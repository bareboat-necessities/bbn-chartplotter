/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

// Chart selection, activation and residency regression tests.
//
// Headless and offline: tiny synthetic catalogs in a temporary directory and
// synthetic charts. Each test drives the production path the app uses:
// catalog selection -> desired charts -> activation plan -> the tiles the
// renderer draws (forEachVisibleTile), with residency and arrival order varied.

#include "charts/chart_plan.hpp"
#include "charts/pack_clip.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/safety_preparation.hpp"
#include "core/navigation.hpp"
#include "core/raster.hpp"
#include "noaa/noaa_catalog.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <unistd.h>

namespace {

namespace fs = std::filesystem;
using Strings = std::vector<std::string>;

void expect(bool value, const std::string& message) {
    if (!value) throw std::runtime_error(message);
}

std::string join(const Strings& values) {
    std::string text;
    for (const auto& value : values) text += (text.empty() ? "" : ",") + value;
    return "[" + text + "]";
}

Strings sorted(Strings values) {
    std::ranges::sort(values);
    return values;
}

// Longitude and latitude in degrees.
struct Area {
    double west, south, east, north;
};

chart::Bounds metres(Area area) {
    const auto low = chart::mercator(area.west, area.south);
    const auto high = chart::mercator(area.east, area.north);
    return {low.x, low.y, high.x, high.y};
}

chart::DesiredCharts wanted(std::uint64_t generation, unsigned targetBand, chart::NoaaArea view, Strings charts) {
    chart::DesiredCharts desired;
    desired.generation = generation;
    desired.targetBand = targetBand;
    desired.view = view;
    desired.charts = std::move(charts);
    return desired;
}

using Triangle = std::array<std::pair<double, double>, 3>;

std::vector<Triangle> rectangle(Area area) {
    return {{{{area.west, area.south}, {area.east, area.south}, {area.east, area.north}}},
            {{{area.west, area.south}, {area.east, area.north}, {area.west, area.north}}}};
}

// A decoded chart: an opaque coverage fill (order 0, exact coverage) and a
// feature tile that SCAMIN may hide. Without `coverage` it covers its bounds.
chart::Chart makeChart(const std::string& name, Area area, std::vector<Triangle> coverage = {},
                       float scamin = 0.0F, std::string fingerprint = "edition-1",
                       std::string path = {}) {
    const auto bounds = metres(area);
    const chart::Point origin = bounds.center();
    if (coverage.empty()) coverage = rectangle(area);
    chart::Tile fill{origin, {}, chart::coverageTileOrder, 0.0F, {}};
    for (const auto& triangle : coverage) {
        for (const auto& [longitude, latitude] : triangle) {
            const auto point = chart::mercator(longitude, latitude);
            fill.bounds.include(point);
            fill.vertices.push_back({static_cast<float>(point.x - origin.x), static_cast<float>(point.y - origin.y),
                                     0, 0, chart::color(200, 200, 200)});
        }
    }
    chart::Tile features{origin, bounds, 10, scamin,
                         {{0, 0, 0, 0, chart::color(0, 0, 0)}, {1, 0, 0, 0, chart::color(0, 0, 0)},
                          {0, 1, 0, 0, chart::color(0, 0, 0)}}};
    const auto band = static_cast<std::uint32_t>(name[2] - '0');
    // Compilation scales by band, so ties within a band fall to the name.
    constexpr std::array<std::uint32_t, 7> scales{0, 3'000'000, 1'000'000, 300'000, 80'000, 20'000, 5'000};
    chart::Chart result{name, bounds, scales[band], band, {std::move(fill), std::move(features)}};
    result.encSource = {path.empty() ? fs::path("/enc") / (name + ".zip") : fs::path(path), std::nullopt,
                        std::move(fingerprint)};
    return result;
}

// One catalog per test, in its own directory: the catalog reader caches by path.
struct Catalog {
    fs::path root;
    std::map<std::string, Area> cells;

    Catalog(const fs::path& directory, std::map<std::string, Area> entries, const Strings& cached = {})
        : root(directory), cells(std::move(entries)) {
        fs::create_directories(root / "noaa");
        std::ofstream index(root / "noaa" / "catalog-v1.txt");
        index.precision(17);
        index << "NOAA-ENC-COVERAGE-1 " << cells.size() << '\n';
        for (const auto& [cell, area] : cells) {
            index << cell << ' ' << area.west << ' ' << area.south << ' ' << area.east << ' ' << area.north << '\n';
        }
        for (const auto& cell : cached) std::ofstream(root / "noaa" / (cell + ".zip"));
    }
};

chart::View viewAt(double longitude, double latitude, double metersPerPixel, double rotation = 0) {
    return {chart::mercator(longitude, latitude), metersPerPixel, rotation, 0};
}

constexpr chart::Point screen{800, 600};

// A tile the renderer draws: chart, paint order and world copy.
using Drawn = std::tuple<std::string, std::uint32_t, long>;

std::vector<Drawn> drawList(const chart::ActivePlan& plan, const chart::View& view, chart::Point size = screen) {
    std::vector<chart::ChartTiles> tiles;
    tiles.reserve(plan.charts.size());
    for (const auto& entry : plan.charts) tiles.push_back(chart::chartTiles(*entry.chart));
    std::vector<const chart::ChartTiles*> active;
    for (const auto& entry : tiles) active.push_back(&entry);
    std::vector<Drawn> drawn;
    chart::forEachVisibleTile(active, chart::ViewFootprint(view, size),
                              [&](std::size_t index, const chart::Tile& tile, double shift) {
        drawn.emplace_back(active[index]->chart->name, tile.order, std::lround(shift / chart::worldWidth));
    });
    return drawn;
}

// Every tile of `part` appears in `whole`, in the same order.
bool subsequence(const std::vector<Drawn>& part, const std::vector<Drawn>& whole) {
    auto next = whole.begin();
    for (const auto& tile : part) {
        next = std::find(next, whole.end(), tile);
        if (next == whole.end()) return false;
        ++next;
    }
    return true;
}

std::string describe(const std::vector<Drawn>& drawn) {
    std::ostringstream text;
    for (const auto& [name, order, copy] : drawn) text << name << '/' << order << '/' << copy << ' ';
    return text.str();
}

Strings planNames(const chart::ActivePlan& plan, std::optional<chart::ChartRole> role = {}) {
    Strings names;
    for (const auto& entry : plan.charts) {
        if (!role || entry.role == *role) names.push_back(entry.chart->name);
    }
    return names;
}

// The app's flow without threads or a window: the loader's selection and
// residency, and the main loop's activation and renderer draw list.
class Session {
public:
    Session(const Catalog& catalog, std::size_t budget, bool offline = false, Strings pinned = {})
        : catalog_(catalog), offline_(offline), pinned_(std::move(pinned)), cache_(budget) {
        for (const auto& cell : pinned_) cache_.pin(cell);
    }

    // A settled view: select, publish the desired charts and protect them.
    chart::DesiredCharts select(const chart::View& view, unsigned prefetchNm = 0, const Strings& unavailable = {}) {
        const auto viewport = chart::noaaViewport(view, screen);
        selection_ = chart::noaaCellsForViewportAndNearby(viewport, catalog_.root, false, offline_, {}, prefetchNm,
                                                          {}, unavailable);
        auto desired = chart::desiredCharts(++generation_, viewport, selection_, pinned_);
        cache_.show(selection_.visible, selection_.nearby);
        activation_.setDesired(desired);
        return desired;
    }

    // A decoded chart arrives, whichever generation asked for it.
    void deliver(const std::string& cell) {
        if (cache_.contains(cell)) return;
        const auto& added = charts_.emplace_back(decode(cell));
        cache_.add(cell, chart::residentBytes(added));
        activation_.addResident(added);
    }

    // Loads what the plan is waiting for, in the given order if any.
    void loadPending(Strings order = {}) {
        activation_.update();
        if (order.empty()) order = activation_.plan().pending;
        for (const auto& cell : order) deliver(cell);
    }

    void fail(const std::string& cell) { activation_.markFailed(cell, generation_); }

    void evict() {
        for (const auto& cell : cache_.evict()) {
            const auto found = std::ranges::find(charts_, cell, &chart::Chart::name);
            activation_.removeResident(*found);
            activation_.markResourceLimited(cell, generation_);
            charts_.erase(found);
        }
    }

    const chart::ActivePlan& plan() {
        activation_.update();
        return activation_.plan();
    }

    std::vector<Drawn> draw(const chart::View& view) { return drawList(plan(), view); }

    Strings resident() const {
        Strings names;
        for (const auto& entry : charts_) names.push_back(entry.name);
        return sorted(names);
    }

    const chart::NoaaViewSelection& selection() const { return selection_; }

    // Charts decode from the catalog rectangle unless a test supplies a shape.
    std::map<std::string, chart::Chart> shapes;

private:
    chart::Chart decode(const std::string& cell) const {
        if (const auto shape = shapes.find(cell); shape != shapes.end()) return shape->second;
        return makeChart(cell, catalog_.cells.at(cell));
    }

    const Catalog& catalog_;
    bool offline_;
    Strings pinned_;
    std::uint64_t generation_{};
    chart::NoaaViewSelection selection_;
    std::list<chart::Chart> charts_; // Stable addresses, as in the app.
    chart::ChartActivation activation_;
    chart::ResidentChartCache cache_;
};

constexpr std::size_t unlimited = std::size_t{1} << 40;
const std::size_t tightBudget = 4 * chart::residentBytes(makeChart("US5HARBA", {0.1, -0.05, 0.2, 0.05}));

// Overview and coast charts in the west, finer charts the only coverage in the east.
std::map<std::string, Area> mixedCells() {
    return {
        {"US2OVERA", {-2.0, -2.0, 0.1, 2.0}},
        {"US3COSTA", {-0.5, -0.5, 0.1, 0.5}},
        {"US4APPRB", {0.1, -0.2, 0.3, 0.2}},
        {"US5HARBA", {0.1, -0.05, 0.2, 0.05}},
        {"US5HARBB", {0.3, -0.02, 0.34, 0.02}},
    };
}

// Display band 3 near the equator (about 100 m per pixel).
const chart::View coastView = viewAt(0.1, 0.0, 100.0);
// Display band 5 over US5HARBA (about 6 m per pixel).
const chart::View harborView = viewAt(0.15, 0.0, 6.0);
// Band 3, panned west of the coast view.
const chart::View westView = viewAt(-0.3, 0.0, 100.0);

// --- A: history independence --------------------------------------------

void testHistoryIndependence(const fs::path& root) {
    const Catalog catalog(root, mixedCells());
    Session direct(catalog, unlimited);
    direct.select(coastView);
    direct.loadPending();
    const auto expected = direct.draw(coastView);
    expect(sorted(planNames(direct.plan())) == Strings{"US2OVERA", "US3COSTA", "US4APPRB", "US5HARBB"},
           "A: the coast view selected " + join(planNames(direct.plan())));
    expect(direct.plan().complete(), "A: the coast view is not complete once its charts loaded");

    // Zoom in, pan, zoom out: the same view draws the same tiles.
    Session travelled(catalog, unlimited);
    for (const auto& view : {harborView, westView, coastView, harborView, coastView}) {
        travelled.select(view);
        travelled.loadPending();
        expect(travelled.plan().complete(), "A: a view along the way did not settle");
    }
    expect(travelled.resident().size() > direct.resident().size(),
           "A: the travelled session should hold extra resident charts");
    expect(travelled.draw(coastView) == expected,
           "A: zooming in and out changed the coast view: " + describe(travelled.draw(coastView)) +
           "instead of " + describe(expected));
    expect(planNames(travelled.plan(), chart::ChartRole::fallback).empty(),
           "A: a settled view kept fallbacks");

    // Renderer visibility follows the view even without loads or evictions.
    const auto harbor = travelled.draw(harborView);
    expect(harbor != expected, "A: panning the draw list did not change what was drawn");
}

// --- B: residency independence ---------------------------------------------

void testResidencyIndependence(const fs::path& root) {
    const Catalog catalog(root, mixedCells());
    Session large(catalog, unlimited);
    Session small(catalog, tightBudget);
    for (const auto& view : {coastView, harborView, westView, coastView, harborView, westView}) {
        for (auto* session : {&large, &small}) {
            session->select(view);
            session->loadPending();
            session->evict();
        }
        // The current view fits even when previous views cannot all stay decoded.
        const auto& smallPlan = small.plan();
        expect(smallPlan.complete(), "B: current view exceeds the test's budget. Kept " +
            join(planNames(smallPlan)) + " and limited " + join(smallPlan.resourceLimited));
        expect(large.draw(view) == small.draw(view),
               "B: residency changed the drawn charts: " + describe(small.draw(view)) + "instead of " +
               describe(large.draw(view)));
    }
    expect(large.resident().size() > small.resident().size(), "B: the small budget retired nothing");
    // Resident is not active: the large cache holds charts the view does not draw.
    const auto active = planNames(large.plan());
    expect(std::ranges::any_of(large.resident(), [&](const std::string& cell) {
        return std::ranges::find(active, cell) == active.end();
    }), "B: every resident chart was drawn");

    // Reselecting the same view after failures keeps the previous view's
    // charts, which may be its only fallback, until the view changes.
    chart::ResidentChartCache cache(200);
    for (const auto* cell : {"US5HARBA", "US2OVERA", "US2OVERB"}) cache.add(cell, 100);
    cache.show({"US5HARBA"});
    cache.show({"US2OVERA"});
    cache.reselect({"US2OVERB"});
    const auto kept = cache.evict();
    expect(cache.contains("US5HARBA") && cache.contains("US2OVERB") && kept == Strings{"US2OVERA"},
           "B: reselecting a view released the previous view's charts");
    cache.show({"US2OVERB"});
    cache.add("US2OVERC", 60);
    expect(cache.evict() == Strings{"US2OVERC"}, "B: recently shown cells lost priority to unrelated cells");

    // Visible charts use the selection's rank even when they arrive out of order.
    // Predictions use any remaining room before recent charts.
    chart::ResidentChartCache pressure(100);
    const Strings predictions{"predicted", "other prediction"};
    pressure.show({"near", "far"}, predictions);
    pressure.add("far", 75);
    pressure.add("near", 60);
    pressure.add("recent", 40);
    pressure.add("predicted", 40);
    pressure.add("other prediction", 40);
    expect(sorted(pressure.evict()) == Strings{"far", "other prediction", "recent"} && pressure.bytes() == 100,
           "B: memory pressure did not prioritize the selected charts and predicted pan/zoom");
    pressure.pin("explicit");
    pressure.add("explicit", 120);
    expect(sorted(pressure.evict()) == Strings{"near", "predicted"} && pressure.bytes() == 120,
           "B: a pinned oversized chart should evict all ordinary residents");
}

// --- C: arrival-order independence -----------------------------------------

void testArrivalOrder(const fs::path& root) {
    auto cells = mixedCells();
    // Two charts of one band and scale overlap: their order is by name.
    cells.emplace("US3COSTB", Area{-0.3, -0.4, 0.1, 0.4});
    const Catalog catalog(root, cells);
    std::optional<std::vector<Drawn>> expected;
    Strings order;
    {
        Session first(catalog, unlimited);
        order = first.select(coastView).charts;
    }
    std::ranges::sort(order);
    do {
        Session session(catalog, unlimited);
        session.select(coastView);
        std::vector<Drawn> previous;
        for (const auto& cell : order) {
            session.deliver(cell);
            // Each partial plan is the final plan less the charts still to come.
            const auto drawn = session.draw(coastView);
            expect(subsequence(previous, drawn), "C: a later chart reordered or removed earlier ones");
            previous = drawn;
        }
        const auto drawn = session.draw(coastView);
        if (!expected) expected = drawn;
        expect(drawn == *expected, "C: arrival order " + join(order) + " drew " + describe(drawn) +
               "instead of " + describe(*expected));
    } while (std::ranges::next_permutation(order).found);
    const auto first = std::ranges::find(*expected, Drawn{"US3COSTA", 0, 0});
    const auto second = std::ranges::find(*expected, Drawn{"US3COSTB", 0, 0});
    expect(first < second, "C: charts of equal band and scale were not ordered by name");

    // Finer gap charts paint beneath the preferred band, whichever arrives first.
    Session partial(catalog, unlimited);
    partial.select(coastView);
    partial.deliver("US2OVERA");
    partial.deliver("US5HARBB");
    const auto names = planNames(partial.plan());
    expect(names == Strings{"US5HARBB", "US2OVERA"}, "C: a partial plan is out of paint order: " + join(names));
}

// --- D: mixed-scale coverage, online and offline ------------------------------

void testMixedScaleCoverage(const fs::path& root) {
    const auto cells = mixedCells();
    Strings all;
    for (const auto& [cell, area] : cells) all.push_back(cell);
    const Catalog catalog(root / "all", cells, all);
    const Strings expected{"US2OVERA", "US3COSTA", "US4APPRB", "US5HARBB"};
    for (const bool offline : {false, true}) {
        Session session(catalog, unlimited, offline);
        const auto desired = session.select(coastView);
        expect(sorted(desired.charts) == expected,
               std::string("D: ") + (offline ? "offline" : "online") + " selected " + join(desired.charts));
        expect(desired.targetBand == 3 && desired.unavailable.empty() && !desired.truncated,
               "D: unexpected target band or gaps for the coast view");
        session.loadPending();
        // The finer approach chart is the only coverage east of the coast chart.
        const auto east = chart::chartAt(session.plan().charts, chart::mercator(0.25, 0.1));
        expect(east && east->name == "US4APPRB", "D: the only coverage of the east was not drawn");
        const auto west = chart::chartAt(session.plan().charts, chart::mercator(-0.2, 0.0));
        expect(west && west->name == "US3COSTA", "D: the coast chart did not cover the overview");
        const auto& plan = session.plan();
        const auto fill = std::ranges::find(plan.charts, "US4APPRB", [](const auto& entry) { return entry.chart->name; });
        expect(fill != plan.charts.end() && fill->role == chart::ChartRole::fill,
               "D: a finer gap chart was not drawn as fill");
    }

    // Offline without the approach chart, and online after it failed: the
    // same harbor charts fill in and the remaining gap is reported.
    const Catalog partial(root / "partial", cells, {"US2OVERA", "US3COSTA", "US5HARBA", "US5HARBB"});
    Session offline(partial, unlimited, true);
    const auto cached = offline.select(coastView);
    Session online(catalog, unlimited, false);
    const auto failed = online.select(coastView, 0, {"US4APPRB"});
    const Strings fallback{"US2OVERA", "US3COSTA", "US5HARBA", "US5HARBB"};
    expect(sorted(cached.charts) == fallback && sorted(failed.charts) == fallback,
           "D: offline and online fallbacks differ: " + join(cached.charts) + " vs " + join(failed.charts));
    expect(cached.unavailable == Strings{"US4APPRB"} && failed.unavailable == Strings{"US4APPRB"},
           "D: the uncovered gap was not reported");
    offline.loadPending();
    expect(offline.plan().settled() && !offline.plan().complete() && offline.plan().missing == Strings{"US4APPRB"},
           "D: a settled view with a gap reported complete coverage");

    // Zoomed in where only finer bands exist, they are preferred.
    Session harbor(catalog, unlimited);
    const auto desired = harbor.select(harborView);
    expect(sorted(desired.charts) == Strings{"US4APPRB", "US5HARBA"} && desired.targetBand == 5,
           "D: the harbor view selected " + join(desired.charts));
    harbor.loadPending();
    expect(planNames(harbor.plan()) == Strings{"US4APPRB", "US5HARBA"}, "D: the finest chart is not on top");

    // A finer chart needs a minimum gap (here 6 square degrees). Two
    // overlapping rectangles of one cell count once; disjoint ones add up.
    const chart::CoverageRequest request{{0, 0, 10, 10}, 3, 6.0};
    const std::vector<chart::CoverageCandidate> doubled{
        {"US3BASEA", 3, {{0, 0, 10, 9}}}, {"US5SLIVR", 5, {{0, 9, 4, 10}, {0, 9, 4, 10}}}};
    expect(chart::selectCoverage(request, doubled).charts == Strings{"US3BASEA"},
           "D: overlapping rectangles of one cell counted a small gap twice");
    const std::vector<chart::CoverageCandidate> split{
        {"US3BASEA", 3, {{0, 0, 10, 9}}}, {"US5WIDEA", 5, {{0, 9, 4, 10}, {4, 9, 8, 10}}}};
    expect(chart::selectCoverage(request, split).charts == Strings{"US3BASEA", "US5WIDEA"},
           "D: disjoint rectangles of one cell did not add up");
    // A grid of 64 by 63 strips from one cell cuts the gap into more pieces
    // than gap tracking keeps; the area the cell covers is still exact.
    std::vector<chart::Bounds> grid;
    for (int column = 1; column <= 64; ++column) {
        const double west = column * 10.0 / 65 - 0.05;
        grid.push_back({west, 9, west + 0.1, 10});
    }
    for (int row = 1; row <= 63; ++row) {
        const double south = 9 + row / 64.0 - 0.0025;
        grid.push_back({0, south, 10, south + 0.005});
    }
    const std::vector<chart::CoverageCandidate> gridded{
        {"US3BASEA", 3, {{0, 0, 10, 9}}}, {"US5GRIDA", 5, grid}};
    expect(chart::selectCoverage(request, gridded).charts == Strings{"US3BASEA", "US5GRIDA"},
           "D: a cell of many rectangles was measured against merged gap pieces");

    // Tilt foreshortens gaps on screen: about 100 pixels flat, 50 at 60 degrees.
    const Catalog tilted(root / "tilt", {{"US3BASEB", {-0.3, -0.3, -0.1, 0.3}},
                                         {"US5TINYA", {0.1, 0.0, 0.109, 0.009}}});
    const auto at = [&](double tilt) {
        auto view = viewAt(0.0, 0.0, 100.0);
        view.tilt = tilt;
        return sorted(chart::noaaCellsForViewport(chart::noaaViewport(view, screen), tilted.root, false, false));
    };
    expect(at(0) == Strings{"US3BASEB", "US5TINYA"}, "D: a visible gap did not pull in its finer chart");
    expect(at(60) == Strings{"US3BASEB"}, "D: tilt did not shrink the gap on screen");

    const Catalog rotated(root / "rotated", {{"US3CORNR", {0.46, 0.46, 0.48, 0.48}},
                                            {"US3EDGEN", {-0.01, 0.48, 0.01, 0.50}}});
    const auto diamond = chart::noaaViewport(viewAt(0, 0, 100, 45), {800, 800});
    expect(chart::noaaCellsForViewport(diamond, rotated.root, false, false) == Strings{"US3EDGEN"},
           "D: a rotated view selected a cell outside the oriented viewport");

    // Fully covered views still retain every preferred cell for chart precedence.
    // Charts outside the display band and unavailable charts cannot fill that view.
    const auto complete = chart::geographicPolygon(std::array{chart::Point{0, 0}, chart::Point{10, 0},
                                                               chart::Point{10, 10}, chart::Point{0, 10}});
    const std::vector<chart::CoverageCandidate> covered{
        {"US3FIRST", 3, {{0, 0, 10, 10}}, 0, true, {complete}},
        {"US3PEERS", 3, {{0, 0, 10, 10}}, 1, true, {complete}},
        {"US5FINEA", 5, {{0, 0, 10, 10}}, 0, true, {complete}},
        {"US3ABSNT", 3, {{0, 0, 10, 10}}, 0, false, {complete}}};
    const auto selection = chart::selectCoverage(request, covered);
    expect(selection.charts == Strings{"US3FIRST", "US3PEERS"} && selection.unavailable.empty(),
           "D: complete exact coverage changed preferred chart selection or added unnecessary fallback");
}

void testScaleTransitions() {
    using chart::chartBandForScale;
    using chart::chartBandForViewScale;
    expect(chartBandForScale(205'000) == 3 && chartBandForScale(195'000) == 4,
           "Band selection changed its compilation-scale threshold");
    expect(chartBandForViewScale(205'000, 4) == 4 && chartBandForViewScale(215'000, 4) == 3,
           "Band preference oscillated or stuck when zooming out");
    expect(chartBandForViewScale(195'000, 3) == 3 && chartBandForViewScale(185'000, 3) == 4,
           "Band preference oscillated or stuck when zooming in");
    expect(chartBandForViewScale(25'000, 1) == 5 && chartBandForViewScale(1'000'000, 6) == 2,
           "A large scale change failed to span several bands");

    chart::Tile restricted;
    restricted.maxMetersPerPixel = 35;
    for (const double latitude : {25.8, 40.7, 60.2, 70.9}) {
        const auto center = chart::mercator(0, latitude);
        const auto multiplier = 1.0 / chart::projectedToGroundScale(center.y);
        const chart::ViewFootprint close({center, 34 * multiplier, 45, 65}, screen);
        const chart::ViewFootprint wide({center, 36 * multiplier}, screen);
        expect(close.showsAtScale(restricted) && !wide.showsAtScale(restricted),
               "Feature scale limits differed for equivalent ground views");
        expect(close.showsAtScale(restricted, 35), "The source cutoff excluded its boundary");
    }
}

// --- E: exact coverage, holes, SCAMIN and footprints -------------------------

void testCoveragePolygons() {
    // A coarse chart over the west, and a finer chart whose coverage is an L
    // with a hole: its rectangle is only a search hint.
    const auto coarse = makeChart("US3COARS", {0.0, 0.0, 0.6, 1.0});
    std::vector<Triangle> shape;
    for (const Area piece : {Area{0.2, 0.2, 0.8, 0.3}, Area{0.2, 0.3, 0.3, 0.4}, Area{0.4, 0.3, 0.8, 0.4},
                             Area{0.2, 0.4, 0.8, 0.5}, Area{0.2, 0.5, 0.5, 0.8}}) {
        for (const auto& triangle : rectangle(piece)) shape.push_back(triangle);
    }
    const auto fine = makeChart("US5FINEL", {0.2, 0.2, 0.8, 0.8}, shape, 10.0F);
    const chart::NoaaArea area{-0.5, -0.5, 1.5, 1.5};

    chart::ChartActivation activation;
    activation.addResident(fine);
    activation.addResident(coarse);
    activation.setDesired(wanted(1, 5, area, {"US3COARS", "US5FINEL"}));
    activation.update();
    const auto at = [&](double longitude, double latitude) {
        const auto* shown = chart::chartAt(activation.plan().charts, chart::mercator(longitude, latitude));
        return shown ? shown->name : std::string("gap");
    };
    // Preferred at band 5: the finer chart replaces the coarse one exactly within its coverage.
    expect(at(0.25, 0.25) == "US5FINEL", "E: the fine coverage did not replace the coarse chart");
    expect(at(0.35, 0.35) == "US3COARS", "E: the hole in the fine coverage hid the coarse chart");
    expect(at(0.55, 0.7) == "US3COARS", "E: the fine rectangle outside its coverage hid the coarse chart");
    expect(at(0.7, 0.25) == "US5FINEL", "E: the fine coverage outside the coarse chart was not drawn");
    expect(at(0.7, 0.7) == "gap", "E: a point no coverage contains was not a gap");
    expect(at(1.2, 1.2) == "gap", "E: a point outside every chart was not a gap");

    // At band 3 the finer chart is fill: beneath the coarse chart, shown only where it has no coverage.
    activation.setDesired(wanted(2, 3, area, {"US3COARS", "US5FINEL"}));
    activation.update();
    expect(at(0.25, 0.25) == "US3COARS", "E: fill painted over the preferred chart");
    expect(at(0.7, 0.25) == "US5FINEL", "E: fill was not drawn where it is the only coverage");

    // SCAMIN hides feature tiles, not the chart or its coverage.
    const chart::View close = viewAt(0.5, 0.5, 5.0);
    const chart::View wide = viewAt(0.5, 0.5, 400.0);
    const auto feature = Drawn{"US5FINEL", 10, 0};
    const auto fill = Drawn{"US5FINEL", 0, 0};
    const auto closeTiles = drawList(activation.plan(), close);
    const auto wideTiles = drawList(activation.plan(), wide);
    expect(std::ranges::find(closeTiles, feature) != closeTiles.end(), "E: SCAMIN hid a feature at a close scale");
    expect(std::ranges::find(wideTiles, feature) == wideTiles.end(), "E: SCAMIN did not hide a feature");
    expect(std::ranges::find(wideTiles, fill) != wideTiles.end(), "E: SCAMIN hid the chart's coverage");

    // Across the antimeridian each chart is drawn once, on the world copy in view.
    const auto west = makeChart("US3DATEW", {179.5, -0.5, 180.0, 0.5});
    const auto east = makeChart("US3DATEE", {-180.0, -0.5, -179.5, 0.5});
    chart::ChartActivation dateline;
    dateline.addResident(east);
    dateline.addResident(west);
    dateline.setDesired(wanted(1, 3, chart::NoaaArea{179.0, -1.0, -179.0, 1.0}, {"US3DATEW", "US3DATEE"}));
    dateline.update();
    for (const double center : {180.0, -180.0}) {
        const auto drawn = drawList(dateline.plan(), viewAt(center, 0.0, 300.0));
        const auto copies = [&](const std::string& name) {
            return std::ranges::count_if(drawn, [&](const Drawn& tile) {
                return std::get<0>(tile) == name && std::get<1>(tile) == 0;
            });
        };
        expect(copies("US3DATEW") == 1 && copies("US3DATEE") == 1,
               "E: the antimeridian view drew " + describe(drawn));
    }
    const auto across = chart::chartAt(dateline.plan().charts, {chart::worldWidth * 0.5 + 1000.0, 0.0});
    expect(across && across->name == "US3DATEE", "E: coverage across the antimeridian was not found");

    // Rotated views use their exact footprint, not its bounding box.
    const double kilometre = 1000.0 / chart::metersPerDegree;
    const auto corner = makeChart("US5CORNR", {51 * kilometre, 51 * kilometre, 53 * kilometre, 53 * kilometre});
    const auto edge = makeChart("US5EDGEN", {-kilometre, 54 * kilometre, kilometre, 56 * kilometre});
    chart::ChartActivation rotated;
    rotated.addResident(corner);
    rotated.addResident(edge);
    rotated.update();
    const auto names = [](const std::vector<Drawn>& drawn) {
        Strings result;
        for (const auto& tile : drawn) {
            if (std::get<1>(tile) == 0) result.push_back(std::get<0>(tile));
        }
        return result;
    };
    const chart::Point square{800, 800};
    expect(names(drawList(rotated.plan(), viewAt(0, 0, 100.0, 45.0), square)) == Strings{"US5EDGEN"},
           "E: a rotated view drew outside its footprint");
    expect(names(drawList(rotated.plan(), viewAt(0, 0, 100.0, 0.0), square)).empty(),
           "E: an unrotated view drew outside its footprint");
}

void testInlandOverCommunity() {
    using namespace chart;
    auto background = makeChart("US2OSEAA", {7.4, 50.1, 7.9, 50.5});
    background.inventoryId = "openseamap:b2";
    auto river = makeChart("US6LAHNA", {7.60, 50.30, 7.65, 50.32});
    river.inventoryId = "elwis:1W7LA130";
    ChartActivation activation;
    activation.setDesired(wanted(1, 2, {7.4, 50.1, 7.9, 50.5}, {river.id(), background.id()}));
    activation.addResident(background);
    activation.update();
    const auto channel = mercator(7.62, 50.31);
    expect(chartAt(activation.plan().charts, channel) == &background, "Missing OSEA while ELWIS is pending");
    activation.addResident(river);
    activation.update();
    expect(chartAt(activation.plan().charts, channel) == &river &&
           chartAt(activation.plan().charts, mercator(7.7, 50.31)) == &background,
           "A late ELWIS fill must paint above OSEA only within its coverage");
    ChartProviderSelection providers;
    providers.set(ChartProvider::elwis, false);
    activation.update(providers);
    expect(chartAt(activation.plan().charts, channel) == &background, "Hiding ELWIS must expose OSEA");
}

void testOfficialOverLegacy() {
    using namespace chart;
    // The same band and area. The old chart has the finer scale and a later name.
    auto legacy = makeChart("US4XXXXX", {-1, -1, 1, 1});
    legacy.inventoryId = "cm93:D03900858";
    legacy.compilationScale = 50'000;
    auto official = makeChart("US4APPRA", {-1, -1, 0, 1});
    auto finer = makeChart("US5LEGAC", {-0.5, -0.5, 0.5, 0.5});
    finer.inventoryId = "cm93:F03900858";
    for (const bool officialFirst : {false, true}) {
        ChartActivation activation;
        activation.setDesired(wanted(1, 5, {-1, -1, 1, 1}, {legacy.id(), official.id(), finer.id()}));
        for (const auto* chart : officialFirst ? std::array{&official, &legacy, &finer} : std::array{&finer, &legacy, &official}) {
            activation.addResident(*chart);
        }
        activation.update();
        const auto& charts = activation.plan().charts;
        expect(chartAt(charts, mercator(-0.8, 0)) == &official && chartAt(charts, mercator(0.8, 0)) == &legacy &&
               chartAt(charts, mercator(-0.2, 0)) == &finer,
               "An official chart lies above CM93 of its band and below finer CM93 charts");
    }
}

void testProviderLayers() {
    using namespace chart;
    const NoaaArea area{-1, -1, 1, 1};
    const std::array sources{
        std::pair{ChartProvider::noaa, "US5TEST1"}, std::pair{ChartProvider::local, "file:8:/US5TEST"},
        std::pair{ChartProvider::usace, "usace:TEST"}, std::pair{ChartProvider::elwis, "elwis:TEST"},
        std::pair{ChartProvider::openseamap, "openseamap:TEST"}, std::pair{ChartProvider::cm93, "cm93:F03900858"},
        std::pair{ChartProvider::brasil, "brasil:123"}, std::pair{ChartProvider::peru, "peru:123"}};
    std::list<Chart> residents;
    ChartActivation activation;
    auto desired = wanted(1, 5, area, {});
    for (const auto& [provider, id] : sources) {
        auto& entry = residents.emplace_back(makeChart("US5TEST1", {-1, -1, 1, 1}));
        entry.inventoryId = id;
        if (provider == ChartProvider::brasil || provider == ChartProvider::peru) {
            entry.tiles.clear();
            auto page = std::make_shared<ChartRasterPage>();
            page->raster = {entry.bounds, 1, 1, {1, 2, 3, 255}};
            entry.rasterPage = std::move(page);
            desired.rasterCells.push_back(id);
        }
        activation.addResident(entry);
        desired.charts.push_back(id);
        desired.pinned.push_back(id);
    }
    ChartProviderSelection selection{0};
    activation.update(selection);
    expect(activation.plan().charts.empty(), "Hidden providers leaked into the initial resident plan");
    activation.setDesired(desired);
    for (const auto& [provider, id] : sources) {
        selection.set(provider, true);
        activation.update(selection);
        const auto& plan = activation.plan();
        expect(plan.complete() && plan.charts.size() == 1 && plan.charts.front().chart->id() == id,
               "Only the selected provider may draw, including pinned charts");
        selection.set(provider, false);
    }
    activation.update();
    expect(activation.plan().charts.size() == sources.size(), "Showing all did not restore the resident providers");
    auto next = wanted(2, 5, area, {"US5WAIT1", "brasil:456"});
    next.unavailable = {"elwis:404"};
    next.rasterCells = {"brasil:456"};
    activation.setDesired(next);
    selection.set(ChartProvider::noaa, true);
    activation.update(selection);
    const auto& fallback = activation.plan();
    expect(fallback.charts.size() == 1 && fallback.charts.front().role == ChartRole::fallback &&
           fallback.charts.front().chart->id() == "US5TEST1" && fallback.pending == Strings{"US5WAIT1"} &&
           fallback.missing.empty(), "Hidden sheets or unavailable cells leaked into the fallback plan");
}

void testPackRegions() {
    using namespace chart;
    ChartQuilt quilt;
    CoverageRequest request{{15,50,20,55}, 2, 0};
    request.quilt = &quilt;
    request.center = Point{19,51};
    auto west = std::make_shared<const std::string>(
        R"({"type":"MultiPolygon","coordinates":[[[[15,50],[20,55],[15,55],[15,50]],[[16,53],[16,54],[17,54],[17,53],[16,53]]]]})");
    auto east = std::make_shared<const std::string>(
        R"({"type":"MultiPolygon","coordinates":[[[[15,50],[20,50],[20,55],[15,50]]]]})");
    std::array cells{CoverageCandidate{"openseamap:b2_150000000_500000000", 2, {request.view}}};
    auto& masks = cells.front().packRegions;
    masks.push_back(west);
    auto select = [&] { return selectCoverage(request, cells); };
    expect(select().charts.size() == 1 && select().stack.empty(), "Sloping border must limit the chart piano");
    request.center = Point{16.5,53.5};
    expect(select().stack.empty(), "Pack hole filled by overview tile");
    request.center = Point{19,51};
    request.view = {18.9,50.9,19.1,51.1};
    expect(select().charts.empty(), "B2 leaked outside installed region");
    Chart page;
    auto& tile = page.tiles.emplace_back();
    for (const auto& p : std::array{Point{15,50},Point{20,50},Point{20,55},Point{15,50},Point{20,55},Point{15,55}}) {
        auto at = mercator(p.x,p.y);
        tile.bounds.include(at);
        tile.vertices.push_back({float(at.x),float(at.y)});
    }
    page.bounds = tile.bounds;
    tile.markFeature(1, 0);
    auto outside = page;
    clipPackPage(outside, std::array{std::make_shared<const std::string>(
        R"({"type":"MultiPolygon","coordinates":[[[[1,1],[2,1],[1,2],[1,1]]]]})")}, {});
    expect(outside.tiles.empty() && !coverageContains(outside, mercator(19,51)), "Empty page still claims coverage");
    auto clipped = page;
    clipPackPage(clipped, masks, {});
    expect(!clipped.meshPage && clipped.packClipped, "Clipping a whole cell created a page that cuts off edge labels");
    expect(coverageContains(clipped, mercator(15.5,52)) && !coverageContains(clipped, mercator(19,51)) &&
           !coverageContains(clipped, mercator(16.5,53.5)), "Boundary mesh leaked outside regional coverage");
    expect(clipped.tiles.at(0).featureRanges.at(0).vertexCount == clipped.tiles.at(0).vertices.size(),
           "Clipped geometry lost feature picking ranges");
    masks.push_back(east);
    clipPackPage(page, masks, {});
    expect(coverageContains(page, mercator(19,51)), "Shared mesh omitted the second region");
    expect(select().charts.size() == 1 && select().stack.size() == 1, "Second pack lost a shared B2");
    masks.clear();
    expect(select().charts.size() == 1, "Independent coverage should stay available");
}

void testCommunityGapFill() {
    using chart::Bounds;
    using chart::CoverageCandidate;
    using chart::CoverageRequest;
    const Bounds view{0, 0, 2, 1}, west{0, 0, 1, 1}, east{1, 0, 2, 1}, wide{-5, -5, 5, 5};
    const CoverageRequest request{view, 4, 1e-6};
    std::vector<CoverageCandidate> tiles{
        {"openseamap:b1_wide", 1, {wide}, 0, true},
        {"openseamap:b2_wide", 2, {wide}, 0, true},
        {"openseamap:b4_west", 4, {west}, 0, true}};
    auto s = selectCoverage(request, tiles);
    expect(s.charts == Strings{"openseamap:b4_west", "openseamap:b2_wide"} && s.unavailable.empty(),
           "Water without an Approach tile must keep the next broader chart");
    tiles.push_back({"openseamap:b4_east", 4, {east}, 0, true});
    s = selectCoverage(request, tiles);
    expect(sorted(s.charts) == Strings{"openseamap:b4_east", "openseamap:b4_west"},
           "A broader chart was loaded beneath complete detail");
    tiles.back().usable = false;
    s = selectCoverage(request, tiles);
    expect(s.charts == Strings{"openseamap:b4_west", "openseamap:b2_wide"},
           "A detailed tile that cannot be loaded must leave the broader chart");
    tiles[0].usable = tiles[1].usable = false;
    s = selectCoverage(request, tiles);
    expect(s.charts == Strings{"openseamap:b4_west"} && s.unavailable == Strings{"openseamap:b4_east"},
           "Report the missing detail once, not every broader chart behind it");
    tiles[0].usable = tiles[1].usable = true;
    chart::ChartQuilt quilt;
    quilt.hidden = {"openseamap:b4_west"};
    auto filtered = request;
    filtered.quilt = &quilt;
    s = selectCoverage(filtered, std::span(tiles).subspan(2, 1));
    expect(s.charts.empty() && s.unavailable.empty(), "A hidden chart was drawn or reported missing");
    tiles.back().usable = true;
    s = selectCoverage(filtered, tiles);
    expect(s.charts == Strings{"openseamap:b4_east"}, "A broader chart replaced a hidden one");
    tiles.push_back({"US3BASE1", 3, {view}, 0, true});
    s = selectCoverage(request, tiles);
    expect(s.charts == Strings{"US3BASE1"}, "Community coverage displaced an official chart");
}

void testChartPiano(const fs::path& root) {
    using namespace chart;
    const Bounds bounds{-1, -1, 1, 1};
    const auto ring = [](double d) {
        return std::array{Point{-d,-d}, Point{d,-d}, Point{d,d}, Point{-d,d}};
    };
    const auto outline = geographicPolygon(ring(1));
    const auto hole = geographicPolygon(ring(.5), {}, true);
    const std::array cells{
        CoverageCandidate{"US3BASE1", 3, {bounds}, 0, true, {outline}},
        CoverageCandidate{"US4HOLE1", 4, {bounds}, 0, true, {outline, hole}},
        CoverageCandidate{"US5PORT1", 5, {bounds}, 0, true},
        CoverageCandidate{"US5MISS1", 5, {bounds}, 0, false},
        CoverageCandidate{"openseamap:margin", 5, {bounds}, 0, true, {}, true}};
    ChartQuilt quilt;
    CoverageRequest request{bounds, 3, 0};
    request.quilt = &quilt;
    request.center = Point{0, 0};
    auto s = selectCoverage(request, cells);
    expect(s.stack.size() == 2 && s.stack.front().id == "US3BASE1" && !s.stack.front().polygon.empty() &&
           s.stack.back().id == "US5PORT1" && s.charts == Strings{"US3BASE1"},
           "Piano needs covered cells but not holes, missing archives or symbol margins");
    quilt.reference = "US5PORT1";
    s = selectCoverage(request, cells);
    expect(s.charts.front() == quilt.reference && s.charts.size() == 2,
           "A reference outside the automatic band must enter visible work");
    auto retry = cells;
    retry[2].usable = false;
    s = selectCoverage(request, retry);
    expect(s.charts == Strings{"US3BASE1"} && s.stack.size() == 2 &&
           s.stack.back().id == quilt.reference && !s.stack.back().available,
           "A temporarily unavailable reference must retain its key without claiming coverage");
    s = selectCoverage(request, cells);
    expect(s.charts.front() == quilt.reference && s.stack.back().available, "Reference did not recover");
    quilt = {};
    quilt.hidden.insert("US3BASE1");
    s = selectCoverage(request, cells);
    expect(s.stack.size() == 2 && std::ranges::find(s.charts, "US5PORT1") != s.charts.end() &&
           std::ranges::find(s.charts, "US3BASE1") == s.charts.end() && s.unavailable.empty(),
           "A hidden chart claimed coverage or disappeared from the piano");

    // A fully covered sheet must remain available across the antimeridian.
    auto view = noaaViewport(viewAt(-179.99, 0., 5.), {1024, 600});
    std::array<ChartInventoryCell, 2> sheets{};
    for (auto& cell : sheets) {
        cell.provider = ChartProvider::peru;
        cell.coverage = {{179, -1, 181, 1}};
        cell.cachedParts = true;
    }
    sheets[0].cell = "112";
    sheets[0].compilationScale = 100000;
    sheets[1].cell = "1124";
    sheets[1].compilationScale = 20000;
    const auto select = [&] {
        view.quilt = std::make_shared<ChartQuilt>(quilt);
        return chartCellsForViewportAndNearby(view, sheets, root, false, false, true, {}, 0);
    };
    quilt = {};
    auto selected = select();
    expect(selected.visible == Strings{"peru:1124"} && selected.stack.size() == 2,
           "Covered raster sheet missing from a wrapped chart stack");
    quilt.reference = "peru:112";
    expect(select().visible == Strings{"peru:112"}, "The elected sheet did not win the raster gap pass");
    quilt.reference.clear();
    quilt.hidden.insert("peru:1124");
    expect(select().visible == Strings{"peru:112"} && select().stack.size() == 2,
           "Hiding a raster sheet did not expose the next scale");

    ChartActivation activation;
    auto a = makeChart("US3BASE1", {-1, -1, 1, 1});
    auto b = makeChart("US5PORT1", {-1, -1, 1, 1});
    activation.addResident(b);
    activation.addResident(a);
    expect(!activation.following() && activation.centerStack(mercator(-75, 40), {}).empty() &&
           activation.centerStack(a.bounds.center(), {}).size() == 2 &&
           activation.centerStack(mercator(1.1, 0), {}).empty(),
           "Resident-only piano must follow the initial fit and subsequent pans without a catalogue");
    quilt = {};
    quilt.reference = a.id();
    activation.update({}, quilt);
    expect(chartAt(activation.plan().charts, {}) == &a && activation.plan().charts.size() == 2,
           "Paint and pick order did not follow the reference");
    quilt.single = true;
    activation.update({}, quilt);
    expect(activation.plan().drawOrder() == std::vector<const Chart*>{&a}, "Single chart did not isolate its source");
    quilt = {};
    activation.update({}, quilt);
    expect(chartAt(activation.plan().charts, {}) == &b, "Reset did not restore automatic chart order");
    auto pending = wanted(1, 5, {-1,-1,1,1}, {"US5WAIT1", a.id()});
    pending.pinned.push_back(a.id());
    activation.setDesired(pending);
    quilt.hidden = {a.id(), b.id()};
    activation.update({}, quilt);
    expect(activation.plan().charts.empty() && activation.plan().pending == Strings{"US5WAIT1"} &&
           activation.centerStack({}, {}).size() == 1, "A hidden pin or fallback leaked into the activation plan");
    auto raster = makeChart("US5RAST1", {-1, -1, 1, 1});
    raster.inventoryId = "peru:112";
    auto page = std::make_shared<ChartRasterPage>();
    raster.rasterPage = page;
    activation.addResident(raster);
    auto mixed = wanted(2, 5, {-1,-1,1,1}, {raster.id(), a.id()});
    mixed.quilt = std::make_shared<ChartQuilt>();
    activation.setDesired(mixed);
    quilt = {};
    quilt.reference = raster.id();
    page->raster = {raster.bounds, 1, 1, {0, 0, 0, 255}};
    activation.update({}, quilt);
    expect(activation.plan().charts.size() == 2, "A previous viewport's page flashed over the new selection");
    mixed.generation++;
    mixed.quilt = std::make_shared<ChartQuilt>(quilt);
    activation.setDesired(mixed);
    page->raster = {};
    activation.update({}, quilt);
    expect(activation.plan().charts.size() == 2, "A sheet without pixels suppressed vector coverage");
    page->raster = {raster.bounds, 1, 1, {0, 0, 0, 255}};
    activation.update({}, quilt);
    expect(activation.plan().drawOrder() == std::vector<const Chart*>{&raster},
           "Vector geometry obscured the selected raster quilt");
    quilt.reference = "peru:1124";
    activation.update({}, quilt);
    expect(activation.plan().drawOrder() == std::vector<const Chart*>{&raster},
           "A switch between raster sheets flashed the underlying vector quilt");
    activation.update();
    expect(activation.plan().charts.size() == 2, "Reset waited for the loader to release the reference");
}

// Of an S-57 and an S-101 chart of one cell only one is drawn.
void testChartEditions() {
    using namespace chart;
    const Bounds area{-1, -1, 1, 1};
    const std::string s57 = "FR571260", s101 = "101FR00571260";
    struct Case {
        const char* name;
        std::string s57Date, s101Date, drawn;
        std::set<std::string, std::less<>> chosen{}, hidden{};
        bool s101Usable{true};
        Bounds s101Bounds{-1, -1, 1, 1};
    };
    const std::vector<Case> cases{
        {"newer S-101", "20250101", "2025-01-02", s101},
        {"newer S-57", "2025-01-03", "20250102", s57},
        {"same date", "20250102", "20250102", s101},
        {"unknown S-57 date", "", "20250102", s101},
        {"user keeps S-57", "20250101", "20250102", s57, {s57}},
        {"user keeps S-101", "20250103", "20250102", s101, {s101}},
        {"hidden S-101", "20250101", "20250102", s57, {}, {s101}},
        {"hidden S-57", "20250103", "20250102", s101, {}, {s57}},
        {"unavailable S-101", "20250101", "20250102", s57, {}, {}, false},
        {"elsewhere", "20250101", "20250102", s57 + ' ' + s101, {}, {}, true, {2, -1, 3, 1}},
    };
    for (const auto& test : cases) {
        ChartQuilt quilt;
        quilt.editions = test.chosen;
        quilt.hidden = test.hidden;
        CoverageRequest request{{-1, -1, 3, 1}, 5, 0};
        request.quilt = &quilt;
        request.center = Point{0, 0};
        std::array candidates{CoverageCandidate{s57, 5, {area}}, CoverageCandidate{s101, 5, {test.s101Bounds}, 0, test.s101Usable}};
        candidates[0].cell = s57;
        candidates[0].issueDate = test.s57Date;
        candidates[1].cell = s101;
        candidates[1].issueDate = test.s101Date;
        auto charts = selectCoverage(request, candidates).charts;
        std::ranges::sort(charts, std::ranges::greater{});
        std::string drawn;
        for (const auto& chart : charts) drawn += (drawn.empty() ? "" : " ") + chart;
        expect(drawn == test.drawn, (std::string("Wrong chart of a cell in two standards: ") + test.name + " drew " + drawn).c_str());
    }
    expect(chooseEditions(std::array{CellEdition{"a", s57, "", area}, CellEdition{"b", s57, "", area}}, {}).empty(),
           "Charts of one standard need no choice");

    // Resident charts follow the same rule, and both keep their piano keys.
    auto older = makeChart(s57, {-1, -1, 1, 1});
    older.issueDate = "20250101";
    auto newer = makeChart(s101, {-1, -1, 1, 1});
    newer.issueDate = "20250102";
    ChartActivation activation;
    activation.addResident(older);
    activation.addResident(newer);
    ChartQuilt quilt;
    for (const bool override : {false, true}) {
        if (override) quilt.editions = {s57};
        activation.update({}, quilt);
        const auto* drawn = override ? &older : &newer;
        expect(activation.plan().charts.size() == 1 && activation.plan().charts.front().chart == drawn, "Both charts of a cell are drawn");
        const auto stack = activation.centerStack({}, {}, quilt);
        expect(stack.size() == 2 && std::ranges::all_of(stack, [&](const auto& key) {
            return key.sharedCell == s57 && key.s101 == (key.id == s101) && key.replaced == (key.id != drawn->id());
        }), "The piano does not show which chart of a cell is drawn");
    }
}

void testRasterPanCoverage() {
    using namespace chart;
    auto old = makeChart("US5RASTA", {-47, -25, -45, -23});
    old.inventoryId = "brasil:1712";
    old.tiles.clear();
    old.meshPage = ChartMeshPage{metres({-46.5, -24.5, -46, -24}), true};
    auto page = std::make_shared<ChartRasterPage>();
    const auto tileBounds = old.meshPage->region;
    page->tiles.push_back(std::make_shared<ChartRasterTile>(ChartRasterTile{
        {tileBounds, 1, 1, {255, 255, 255, 255}}, tileBounds, {}}));
    old.rasterPage = page;
    auto coast = makeChart("US3RASTA", {-47, -25, -45, -23});
    coast.inventoryId = "brasil:1700";
    coast.tiles.clear();
    auto coastPage = std::make_shared<ChartRasterPage>();
    coastPage->tiles.push_back(std::make_shared<ChartRasterTile>(ChartRasterTile{
        {coast.bounds, 1, 1, {0, 0, 0, 255}}, coast.bounds, {}}));
    coast.rasterPage = coastPage;

    ChartActivation activation;
    activation.addResident(old);
    activation.addResident(coast);
    const auto center = tileBounds.center();
    expect(activation.centerStack(center, {}).size() == 2 &&
           activation.centerStack({center.x + worldWidth, center.y}, {}).size() == 2 &&
           activation.centerStack(mercator(-46.8, -24), {}).size() == 1,
           "Resident raster keys ignored the visible tile or its wrapped world copy");
    auto transparent = std::make_shared<ChartRasterTile>(*page->tiles.front());
    transparent->raster.rgba.back() = 0;
    const auto opaque = std::exchange(page->tiles.front(), transparent);
    expect(activation.centerStack(center, {}).size() == 1, "Transparent tile pixels claimed a piano key");
    page->tiles.front() = opaque;
    old.compilationScale = 15'000;
    coast.compilationScale = 300'000;
    auto close = wanted(1, 3, NoaaArea{-46.5, -24.5, -46, -24}, {old.id(), coast.id()});
    close.meshViewport = metres({-46.6, -24.6, -45.9, -23.9});
    close.rasterViewport = tileBounds;
    close.camera = View{tileBounds.center(), 15};
    {
        ChartActivation single;
        single.addResident(old);
        auto detail = close;
        detail.charts = {old.id()};
        detail.rasterViewport = metres({-46.45, -24.45, -46.05, -24.05});
        single.setDesired(detail);
        single.update();
        expect(single.plan().complete() && single.plan().drawOrder() == std::vector<const Chart*>{&old},
               "A single sheet with resident edge pixels must remain active");
    }
    activation.setDesired(close);
    activation.update();
    const std::vector<ActiveChart> initial{{&coast, ChartRole::preferred}, {&old, ChartRole::preferred}};
    expect(activation.plan().settled() && activation.plan().charts == initial,
           "The finer prepared raster is visible above the coarser sheet before panning");

    auto panned = wanted(2, 5, NoaaArea{-46.4, -24.5, -45.9, -24}, {old.id(), coast.id()});
    panned.meshViewport = metres({-46.5, -24.6, -45.8, -23.9});
    panned.rasterViewport = metres({-46.4, -24.5, -45.9, -24});
    activation.setDesired(panned);
    activation.update();
    expect(activation.plan().pending == Strings{old.id()} && activation.plan().charts == initial,
           "Panning across a tile boundary changed the raster paint order while the new strip loaded");

    ChartQuilt only;
    only.reference = old.id();
    only.single = true;
    activation.update({}, only);
    expect(activation.plan().charts == initial, "A partial page removed the underlay before the new strip arrived");

    auto replacement = old;
    replacement.meshPage = ChartMeshPage{*panned.rasterViewport, true};
    auto replacementPage = std::make_shared<ChartRasterPage>();
    replacementPage->tiles.push_back(std::make_shared<ChartRasterTile>(ChartRasterTile{
        {*panned.rasterViewport, 1, 1, {255, 255, 255, 255}}, *panned.rasterViewport, {}}));
    replacement.rasterPage = replacementPage;
    activation.removeResident(old);
    activation.addResident(replacement);
    activation.update();
    const std::vector<ActiveChart> updated{{&coast, ChartRole::preferred}, {&replacement, ChartRole::preferred}};
    expect(activation.plan().settled() && activation.plan().charts == updated,
           "Switch to the replacement after it covers the requested raster view");
}

void testPeruRasterOrder() {
    using namespace chart;
    const auto sheet = [](std::string id, unsigned scale) {
        Chart chart;
        chart.inventoryId = std::move(id);
        chart.compilationScale = scale;
        chart.usageBand = chartBandForScale(scale);
        chart.rasterPage = std::make_shared<ChartRasterPage>();
        return chart;
    };
    const auto overview = sheet("brasil:19001", 10'000'000);
    const auto river = sheet("peru:4101", 75'000);
    const auto port = sheet("peru:4151", 25'000);
    ChartActivation activation;
    auto country = wanted(1, 1, {-82, -19, -68, 1}, {overview.id(), river.id(), port.id()});
    country.camera = View{mercator(-75, -9), 2'800};
    activation.setDesired(country);
    activation.addResident(port);
    activation.addResident(river);
    activation.addResident(overview);
    activation.update();
    expect(activation.plan().drawOrder() == std::vector<const Chart*>{&overview, &river, &port},
           "A late overview must not cover the Amazon panels or the Iquitos inset");
}

void testVectorPagePan() {
    using namespace chart;
    auto resident = makeChart("US5PAGE1", {-1, -1, 1, 1});
    resident.meshPage = ChartMeshPage{metres({-0.5, -0.5, 0.5, 0.5}), true};
    ChartActivation activation;
    activation.addResident(resident);

    auto panned = wanted(1, 5, {-0.25, -0.25, 0.75, 0.25}, {resident.id()});
    panned.meshViewport = metres({-0.25, -0.25, 0.75, 0.25});
    activation.setDesired(panned);
    activation.update();
    expect(planNames(activation.plan()) == Strings{resident.id()} &&
           activation.plan().pending == Strings{resident.id()},
           "Panning beyond a decoded vector page must keep its visible portion while repaging");

    const auto camera = viewAt(0.25, 0, 140);
    expect(!drawList(activation.plan(), camera).empty() &&
           drawList(activation.plan(), viewAt(0.85, 0, 10)).empty(),
           "Partial pages should contribute visible tiles only where the page intersects the view");
    auto nextBand = wanted(2, 4, *panned.view, {"US4PAGE2"});
    nextBand.meshViewport = panned.meshViewport;
    activation.setDesired(nextBand);
    activation.update();
    expect(planNames(activation.plan(), ChartRole::fallback) == Strings{resident.id()} &&
           !drawList(activation.plan(), camera).empty() && activation.plan().pending == nextBand.charts,
           "A band change must keep partial coverage without satisfying the new request");
    auto shifted = wanted(3, 5, {0.75, -0.25, 0.9, 0.25}, {resident.id()});
    shifted.meshViewport = metres({0.75, -0.25, 0.9, 0.25});
    activation.setDesired(shifted);
    activation.update();
    expect(activation.plan().charts.empty() && activation.plan().pending == Strings{resident.id()},
           "A non-overlapping vector page must only remain pending");
}

// --- F: many required cells ---------------------------------------------------

std::map<std::string, Area> grid(int columns, int rows, double size) {
    std::map<std::string, Area> cells;
    for (int column = 0; column < columns; ++column) {
        for (int row = 0; row < rows; ++row) {
            const auto letter = [](int value) {
                return std::string{static_cast<char>('A' + value / 26), static_cast<char>('A' + value % 26)};
            };
            const double west = column * size * 1.25;
            const double south = row * size * 1.25;
            cells.emplace("US5GR" + letter(column) + static_cast<char>('A' + row % 26),
                          Area{west, south, west + size, south + size});
        }
    }
    return cells;
}

void testManyCells(const fs::path& root) {
    // 40 disjoint harbor cells and nothing coarser: each is required coverage.
    const auto cells = grid(8, 5, 0.08);
    Strings all;
    for (const auto& [cell, area] : cells) all.push_back(cell);
    const Catalog catalog(root / "forty", cells, all);
    for (const unsigned displayBand : {1U, 5U}) {
        const chart::NoaaViewport viewport{{-0.05, -0.05, 0.95, 0.6}, displayBand, std::pair{0.45, 0.27}};
        for (const unsigned prefetchNm : {0U, 200U}) {
            for (const bool offline : {false, true}) {
                const auto selection = chart::noaaCellsForViewportAndNearby(viewport, catalog.root, false, offline,
                                                                            {}, prefetchNm);
                expect(sorted(selection.visible) == all && !selection.truncated && selection.targetBand == 5,
                       "F: selected " + std::to_string(selection.visible.size()) + " of 40 required cells");
            }
        }
        expect(chart::noaaCellsForViewport(viewport, catalog.root, false, false).size() == 40,
               "F: the viewport selection dropped required cells");
    }
    // With a view, as interactive --area startup uses it: all 40, nearest the middle of the screen first.
    const auto view = viewAt(0.45, 0.27, 200.0);
    const auto centered = chart::noaaCellsForViewport(chart::noaaViewport(view, screen), catalog.root, false, false);
    expect(sorted(centered) == all, "F: the screen-ordered selection lost cells");
    const auto distance = [&](const std::string& cell) {
        const auto area = cells.at(cell);
        return chart::screenDistance(view, metres(area));
    };
    expect(std::ranges::is_sorted(centered, {}, distance), "F: viewport cells are not ordered from the middle out");
    Session session(catalog, unlimited);
    session.select(viewAt(0.45, 0.27, 200.0), 0);
    session.loadPending();
    expect(session.plan().charts.size() == 40 && session.plan().complete(),
           "F: the plan did not draw all 40 cells");

    // Beyond the limit, coverage is reported as truncated, never as complete.
    const auto many = grid(30, 20, 0.01);
    const Catalog large(root / "many", many);
    const chart::NoaaViewport viewport{{-0.05, -0.05, 0.5, 0.3}, 5, std::pair{0.2, 0.12}};
    const auto selection = chart::noaaCellsForViewportAndNearby(viewport, large.root, false, false, {}, 0);
    expect(selection.visible.size() == chart::maxViewportCharts && selection.truncated,
           "F: an oversized view was not truncated explicitly");
    chart::ChartActivation activation;
    std::list<chart::Chart> decoded;
    for (const auto& cell : selection.visible) activation.addResident(decoded.emplace_back(makeChart(cell, many.at(cell))));
    activation.setDesired(chart::desiredCharts(1, viewport, selection));
    activation.update();
    expect(activation.plan().settled() && !activation.plan().complete(),
           "F: a truncated view reported complete coverage");
}

// --- G: late and failed results --------------------------------------------------

void testLateAndFailedResults(const fs::path& root) {
    const auto a = makeChart("US4LATEA", {0.0, 0.0, 0.4, 0.4});
    const auto b = makeChart("US4LATEB", {0.4, 0.0, 0.8, 0.4});
    const auto c = makeChart("US4LATEC", {0.0, 0.0, 0.8, 0.4});
    const auto d = makeChart("US4LATED", {0.0, 0.0, 0.8, 0.4});
    const chart::NoaaArea here{-0.1, -0.1, 0.9, 0.5};
    const chart::NoaaArea far{20.0, 20.0, 21.0, 21.0};

    chart::ChartActivation activation;
    activation.setDesired(wanted(1, 4, here, {"US4LATEA", "US4LATEB"}));
    activation.addResident(a);
    activation.update();
    expect(planNames(activation.plan()) == Strings{"US4LATEA"} && activation.plan().pending == Strings{"US4LATEB"},
           "G: the first generation did not show its ready chart");

    // A newer view keeps the ready chart beneath while its own chart loads.
    activation.setDesired(wanted(2, 4, here, {"US4LATEC"}));
    activation.update();
    expect(planNames(activation.plan(), chart::ChartRole::fallback) == Strings{"US4LATEA"},
           "G: ready coverage disappeared while the new view loads");
    expect(!activation.setDesired(wanted(1, 4, here, {"US4LATEB"})), "G: an older generation replaced a newer one");

    // A late result for the old generation becomes resident, not active.
    activation.addResident(b);
    activation.update();
    expect(planNames(activation.plan(), chart::ChartRole::fallback) == Strings{"US4LATEA"} &&
           planNames(activation.plan(), chart::ChartRole::preferred).empty(),
           "G: a late result of an older generation was drawn");
    activation.addResident(c);
    activation.update();
    expect(planNames(activation.plan()) == Strings{"US4LATEC"} && activation.plan().complete(),
           "G: fallbacks stayed after the new view's charts loaded");

    // A failure settles the view without completing it, and keeps what was shown beneath.
    activation.setDesired(wanted(3, 4, here, {"US4LATED"}));
    activation.markFailed("US4LATED", 3);
    activation.update();
    expect(activation.plan().settled() && activation.plan().missing == Strings{"US4LATED"} &&
           !activation.plan().complete(), "G: a failed chart was not reported missing");
    expect(planNames(activation.plan(), chart::ChartRole::fallback) == Strings{"US4LATEC"},
           "G: the failed view lost its ready coverage");
    // A failure from an older generation is retried, not reported.
    activation.setDesired(wanted(4, 4, here, {"US4LATED"}));
    activation.update();
    expect(activation.plan().pending == Strings{"US4LATED"} && activation.plan().missing.empty(),
           "G: a stale failure was reported for a newer view");
    activation.markResourceLimited("US4LATED", 4);
    activation.update();
    expect(activation.plan().settled() && !activation.plan().complete() && activation.plan().missing.empty() &&
           activation.plan().resourceLimited == Strings{"US4LATED"},
           "G: a memory eviction should settle the view with a distinct reason");
    // Fallbacks outside the new view are dropped.
    activation.setDesired(wanted(5, 4, far, {"US4LATEF"}));
    activation.update();
    expect(activation.plan().charts.empty(), "G: a chart outside the new view was kept as a fallback");
    // A late success after a failure is drawn when still wanted.
    activation.setDesired(wanted(6, 4, here, {"US4LATED"}));
    activation.markFailed("US4LATED", 6);
    activation.addResident(d);
    activation.update();
    expect(planNames(activation.plan()) == Strings{"US4LATED"} && activation.plan().complete(),
           "G: a chart that loaded after failing was not drawn");

    // One update can retire a drawn chart and bring a new desired set: the
    // main loop destroys the chart before the new set and the next update.
    {
        chart::ChartActivation shown;
        // On the heap, as the main loop's list nodes are.
        auto retired = std::make_unique<chart::Chart>(makeChart("US4RETIR", {0.0, 0.0, 0.4, 0.4}));
        shown.addResident(*retired);
        shown.setDesired(wanted(1, 4, here, {"US4RETIR"}));
        shown.update();
        shown.removeResident(*retired);
        expect(shown.plan().charts.empty(), "G: a retired chart stayed in the stored plan");
        retired.reset();
        shown.setDesired(wanted(2, 4, here, {"US4LATEF"}));
        shown.update();
        expect(shown.plan().charts.empty() && shown.plan().pending == Strings{"US4LATEF"},
               "G: a retired chart came back as a fallback");
    }

    // Through the session: a failed chart's area falls back to other coverage.
    const Catalog catalog(root, mixedCells());
    Session session(catalog, unlimited);
    session.select(coastView);
    session.fail("US4APPRB");
    session.loadPending({"US2OVERA", "US3COSTA", "US5HARBB"});
    expect(session.plan().settled() && session.plan().missing == Strings{"US4APPRB"},
           "G: the session did not settle with its failure");
    const auto retried = session.select(coastView, 200, {"US4APPRB"});
    expect(std::ranges::find(retried.charts, "US5HARBA") != retried.charts.end() &&
           std::ranges::find(session.selection().nearby, "US4APPRB") == session.selection().nearby.end(),
           "G: reselection did not cover the failed chart's area");
}

// --- I: explicit cells, local inputs and fixed-view batch renders ------------------------

void testExplicitInputs(const fs::path& root) {
    // Without desired charts (local files, exchange sets, batch renders) every
    // resident chart is drawn, coarse to fine, whatever the display band.
    const std::array charts{makeChart("US5LOCAL", {0.0, 0.0, 0.1, 0.1}, {}, 0, "one", "/local/a/US5LOCAL.000"),
                            makeChart("US5LOCAL", {0.0, 0.0, 0.1, 0.1}, {}, 0, "two", "/local/b/US5LOCAL.000"),
                            makeChart("US2LOCAL", {-1.0, -1.0, 1.0, 1.0}),
                            makeChart("US4LOCAL", {-0.2, -0.2, 0.2, 0.2})};
    std::optional<Strings> expected;
    std::array order{0, 1, 2, 3};
    do {
        chart::ChartActivation activation;
        for (const auto index : order) activation.addResident(charts[index]);
        activation.update();
        Strings sources;
        for (const auto& entry : activation.plan().charts) sources.push_back(entry.chart->encSource.path.string());
        if (!expected) expected = sources;
        expect(sources == *expected && activation.plan().complete(),
               "I: explicit inputs depend on arrival order: " + join(sources));
        const auto drawn = drawList(activation.plan(), viewAt(0.05, 0.05, 2000.0));
        expect(drawn.size() == 8, "I: a batch render hid explicit inputs: " + describe(drawn));
    } while (std::ranges::next_permutation(order).found);
    expect(*expected == Strings{"/enc/US2LOCAL.zip", "/enc/US4LOCAL.zip", "/local/a/US5LOCAL.000",
                                "/local/b/US5LOCAL.000"}, "I: explicit inputs are not coarse to fine: " +
           join(*expected));

    // An explicitly requested cell stays drawn in an interactive session at any band.
    const Catalog catalog(root, mixedCells());
    Session session(catalog, tightBudget, false, {"US5HARBA"});
    const auto desired = session.select(westView);
    expect(std::ranges::find(desired.charts, "US5HARBA") != desired.charts.end(),
           "I: the requested cell left the desired charts");
    session.loadPending();
    session.evict();
    const auto& plan = session.plan();
    const auto pinned = std::ranges::find(plan.charts, "US5HARBA", [](const auto& entry) { return entry.chart->name; });
    expect(pinned != plan.charts.end() && pinned->role == chart::ChartRole::preferred && plan.complete(),
           "I: the requested cell was hidden by the display band");

    // Fixed --area selection is unchanged: every intersecting cell, no cap.
    const auto cells = grid(8, 5, 0.08);
    const Catalog area(root / "area", cells);
    expect(chart::noaaCellsForArea({-0.05, -0.05, 0.95, 0.6}, area.root, false, false).size() == 40,
           "I: --area selection dropped cells");
}

void testSafetyActivation(const fs::path& root) {
    const chart::SafetyConfiguration effective{1, {}};
    chart::SafetyConfiguration requested{2, {}};
    requested.portrayal.safety_depth = 7;
    requested.portrayal.safety_contour = 8;
    requested.portrayal.shallow_water_dangers = true;
    const auto version = std::make_shared<chart::DatasetGeneration>(root,
        chart::DatasetVersionRef{"source", {}, std::string(64, 'a')}, root / "features.sqlite");
    auto first = makeChart("US5FIRST", {0, 0, 1, 1});
    auto second = makeChart("US5SECOND", {1, 0, 2, 1});
    first.portrayalRevision = second.portrayalRevision = effective.revision;
    first.generation = second.generation = version;
    first.safetyPortrayal = second.safetyPortrayal = chart::CellSafetyPortrayal{30, 30, std::nullopt};

    chart::ChartActivation activation;
    activation.activatePortrayal(effective.revision);
    activation.addResident(first);
    activation.addResident(second);
    const auto desired = wanted(1, 5, {0, 0, 2, 1}, {first.id(), second.id()});
    activation.setDesired(desired);
    activation.update();
    expect(activation.plan().complete() && activation.plan().charts.size() == 2, "Old safety plan is incomplete");

    auto firstReplacement = first;
    auto secondReplacement = second;
    firstReplacement.portrayalRevision = secondReplacement.portrayalRevision = requested.revision;
    firstReplacement.safetyPortrayal = chart::CellSafetyPortrayal{7, 8, 10};
    secondReplacement.safetyPortrayal = chart::CellSafetyPortrayal{7, 8, 8};
    chart::SafetyPreparation preparation(requested, effective, 1U << 20);
    preparation.require(desired);
    preparation.accept(firstReplacement);
    preparation.accept(second); // A completion from a superseded request.
    expect(preparation.status().prepared == 1 && preparation.status().effective.revision == effective.revision,
           "A stale or partial completion changed the effective safety profile");
    activation.addResident(firstReplacement);
    activation.update();
    expect(activation.plan().complete() && activation.plan().charts.size() == 2 &&
           std::ranges::all_of(activation.plan().charts, [&](const auto& active) {
               return active.chart->portrayalRevision == effective.revision;
           }), "A prepared replacement was drawn before activation");
    preparation.accept(secondReplacement);
    preparation.finish([](const auto&) { return true; });
    auto replacements = preparation.release();
    expect(preparation.status().state == chart::SafetyPreparationState::active && replacements.size() == 2,
           "A complete safety profile failed to activate");
    activation.removeResident(firstReplacement);
    for (const auto& chart : replacements) activation.addResident(chart);
    activation.activatePortrayal(preparation.status().effective.revision);
    activation.update();
    expect(activation.plan().complete() && activation.plan().charts.size() == 2 &&
           std::ranges::all_of(activation.plan().charts, [&](const auto& active) {
               return active.chart->portrayalRevision == requested.revision;
           }), "The activated plan mixed safety profiles");

    auto moved = wanted(2, 5, {0, 0, 3, 1}, {first.id(), second.id(), "US5NEWLYVISIBLE"});
    const auto newlyVisible = makeChart("US5NEWLYVISIBLE", {2, 0, 3, 1});
    activation.addResident(newlyVisible);
    activation.setDesired(std::move(moved));
    activation.update();
    expect(activation.plan().pending == Strings{"US5NEWLYVISIBLE"} && activation.plan().charts.size() == 2,
           "A newly visible chart bypassed the effective safety profile");

    chart::SafetyPreparation limited(requested, effective, chart::residentBytes(firstReplacement));
    limited.require(desired);
    limited.accept(firstReplacement);
    limited.accept(secondReplacement);
    limited.finish([](const auto&) { return true; });
    expect(limited.release().empty() && limited.status().state == chart::SafetyPreparationState::failed &&
           limited.status().effective.revision == effective.revision && limited.status().unavailable.contains(second.id()),
           "Memory pressure activated an incomplete replacement set");

    chart::SafetyPreparation stale(requested, effective, 1U << 20);
    stale.require(desired);
    stale.accept(firstReplacement);
    stale.accept(secondReplacement);
    stale.finish([&](const auto& chart) { return chart.id() != first.id(); });
    expect(stale.release().empty() && stale.status().unavailable.contains(first.id()),
           "A superseded dataset generation entered the next profile");

    auto missing = desired;
    missing.unavailable.push_back("US5UNCACHED");
    chart::SafetyPreparation coverage(requested, effective, 1U << 20);
    coverage.require(missing);
    coverage.accept(firstReplacement);
    coverage.accept(secondReplacement);
    coverage.finish([](const auto&) { return true; });
    expect(coverage.release().empty() && coverage.status().effective.revision == effective.revision &&
           coverage.status().unavailable.contains("US5UNCACHED"),
           "A safety profile activated with unavailable coverage");
}

} // namespace

int main() {
    const auto started = std::chrono::steady_clock::now();
    std::string temp = (fs::temp_directory_path() / "chart-plan-tests-XXXXXX").string();
    if (::mkdtemp(temp.data()) == nullptr) return 1;
    const fs::path root(temp);
    int result = 0;
    try {
        chart::ResidentChartCache eviction(100);
        eviction.add("displayed-fallback", 20);
        eviction.add("offscreen", 30);
        eviction.add("desired", 40);
        eviction.show({"desired"});
        expect(eviction.evictOffscreen({"displayed-fallback"}) == Strings{"offscreen"} &&
               eviction.contains("displayed-fallback"), "Pressure must not evict coverage still displayed as fallback");
        chart::ResidentChartCache zoom(100);
        zoom.show({"openseamap:b4_approach"});
        zoom.add("openseamap:b4_approach", 60);
        zoom.show({"openseamap:b5_harbour"});
        expect(zoom.evict().empty(), "Keep the previous band until replacement detail arrives");
        zoom.add("openseamap:b5_harbour", 75);
        expect(zoom.evict() == Strings{"openseamap:b4_approach"} && zoom.contains("openseamap:b5_harbour"),
               "Evict old detail to make room for the visible band");
        testHistoryIndependence(root / "a");
        testResidencyIndependence(root / "b");
        testArrivalOrder(root / "c");
        testMixedScaleCoverage(root / "d");
        testScaleTransitions();
        testCoveragePolygons();
        testInlandOverCommunity();
        testOfficialOverLegacy();
        testProviderLayers();
        testPackRegions();
        testCommunityGapFill();
        testChartPiano(root / "piano");
        testChartEditions();
        testRasterPanCoverage();
        testPeruRasterOrder();
        testVectorPagePan();
        testManyCells(root / "f");
        testLateAndFailedResults(root / "g");
        testExplicitInputs(root / "i");
        testSafetyActivation(root / "safety");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        result = 1;
    }
    fs::remove_all(root);
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - started;
    std::cout << "chart-plan-tests " << (result == 0 ? "passed" : "failed") << " in " << elapsed.count() << " s\n";
    return result;
}
