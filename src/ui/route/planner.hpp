#pragma once
#include "../measure_tool.hpp"
#include <algorithm>
#include <bbn/chart/chartplotter.hpp>
#include <bbn/chart/coordinates.hpp>
#include <bbn/chart/language.hpp>
#include <bbn/chart/presentation.hpp>
#include <format>
#include <fstream>
#include <functional>
#include <iostream>

namespace chart::app {
namespace api = bbn::chart;
class RoutePlanner {
    using Position = bbn::chart::GeoPosition;
    bbn::chart::RouteEditor editor;
    double total{};
    Geodesic last{};
    void measure();
    std::string profileName = "default";
    std::optional<bbn::chart::RoutingProfile> boat;
    bbn::chart::Result<bbn::chart::RoutingProfile> selectedProfile(bbn::chart::Engine &e) const {
        auto active = e.routing().effectiveProfile();
        // A named active profile takes precedence. Keep the fix uncertainty
        // from the navigation facade when falling back to the setup vessel.
        if (boat && active && active.value().origin == bbn::chart::ProfileOrigin::navigation) {
            auto vessel = *boat;
            vessel.horizontalPositionUncertaintyMeters = active.value().horizontalPositionUncertaintyMeters;
            return vessel;
        }
        if ((active && active.value().origin == bbn::chart::ProfileOrigin::navigation) ||
            (!active && active.error().code == bbn::chart::ErrorCode::unavailable))
            return e.routing().profile("default");
        return active;
    }
    std::size_t segment{};
    bbn::chart::RoutingMode mode{bbn::chart::RoutingMode::balanced};
    bool guiding{}, modeSelected{};

    std::chrono::steady_clock::time_point refresh{};
    static constexpr std::array<std::string_view, 9> modes{"Balanced",       "Distance",    "Fewest turns",
                                                           "Fastest",        "Clearance",   "Fairways",
                                                           "Avoid openings", "Avoid locks", "Least delay"};
    std::optional<bbn::chart::RoutingTask> task;
    std::optional<api::Operation> expiry;
    std::shared_ptr<const bbn::chart::RoutingResult> result;
    std::size_t selected{}, count{};
    static constexpr bbn::chart::OverlayId base = 1ULL << 46;

    void draw(api::Engine &, std::string, bool preview = false);

  public:
    void useBoat(bbn::chart::RoutingProfile profile) {
        profile.name = "My boat";
        boat = std::move(profile);
    }
    // Snapshot sessions only. Never infer eligibility from an exported
    // file or load a persisted result as current evidence.
    void preview(bbn::chart::Engine &engine, const std::filesystem::path &file) {
        std::ifstream input(file, std::ios::binary | std::ios::ate);
        auto size = input.tellg();
        if (size < 0 || size > (8 << 20))
            throw std::runtime_error("Cannot open preview GPX");
        std::string xml(static_cast<size_t>(size), char{});
        if (!input.seekg(0).read(xml.data(), size))
            throw std::runtime_error("Truncated preview GPX");
        auto points = bbn::chart::readRouteGpx(xml);
        if (!points)
            throw std::runtime_error(points.error().message);
        auto profile = selectedProfile(engine);
        if (!profile)
            throw std::runtime_error("Select a routing profile before taking a route snapshot");
        editor.replace(std::move(points).value()).value();
        bbn::chart::RoutingRequest request;
        request.vessel = profile.value();
        request.dataPolicy = bbn::chart::RoutingDataPolicy::localCacheOnly;
        auto outcome = engine.routing().validatePassage(editor.points(), request).waitForResult();
        if (!outcome)
            throw std::runtime_error(outcome.error().message);
        result = outcome.value();
        if (result->hasValidatedRoute()) {
            if (engine.routing().needsRevalidation(result->preferred()))
                throw std::runtime_error("Route changed during snapshot validation");
            draw(engine, {}, true);
        } else {
            auto reason = result->issues.empty() ? "Check route evidence" : result->issues.front().reason;
            draw(engine, "UNVERIFIED GPX    " + reason, true);
        }
    }
    const api::RouteDraft &draft() const { return editor.draft(); }
    bool pending() const { return task.has_value(); }
    bool reviewing() const { return reviewingResult() || guiding; }
    bool open() const { return visible; }
    bool typing() const { return bool(submit); }
    double height() const { return visible && panel.valid() ? panel.north - panel.south : 0; }
    bool finish(api::Engine &);
    void clear(api::Engine &);
    void restore(api::Engine &);
    void ownship(api::Engine &);
    void choose(api::Engine &, bool);
    void mark(api::Engine &, Position, bool);
    void edit(api::Engine &, char);
    bool review(api::Engine &, bool);
    void inspect(api::Engine &, int, bool);
    void show(api::Engine &);
    void convert(api::Engine &, std::span<const GeoPoint>);
    void hide(api::Engine &);
    bool handle(api::Engine &, const SDL_Event &, Point, bool busy);
    void layout(api::Presentation &, const MeasureTool::Frame &);
    void cancel();
    std::optional<Position> locate;
    bool chartData{};

  private:
    enum class Page {
        edit,
        tools,
        library,
        points,
        point,
        details,
        leg,
        marks,
        profiles,
        modes,
        boat,
        issues,
        proposal,
        console,
        summary,
        overlap,
        confirmDelete,
        files,
        nearby,
        confirmMark
    };
    struct Item {
        std::string title, icon;
        std::function<void()> action;
        bool primary{};
    };
    struct Button {
        Bounds area;
        std::function<void()> action;
    };
    struct Capture {
        widgets::PointerOwner owner;
        Point start;
        std::function<void()> action;
        bool drag{}, moved{};
    };
    api::Engine *engine{};
    Page page{Page::edit};
    bool visible{}, adding{}, proposal{}, accepted{}, keyboardNumbers{}, upper{}, minimized{};
    std::size_t point{}, offset{}, issue{};
    std::optional<size_t> repair;
    std::optional<api::RouteEditor> repaired;
    std::optional<api::RouteDraft> splitTail;
    std::vector<std::string> names;
    std::vector<api::RoutePoint> marks;
    std::vector<size_t> overlap;
    std::string notice, heading, detail, field, entry, savedName;
    std::function<void(std::string)> submit;
    std::optional<api::RoutingProfile> profile;
    std::array<std::optional<double>, 15> vesselValues{};
    bool confirmed{};
    void configure(const api::RoutingProfile &);
    void confirmProfile();
    std::vector<api::RoutePoint> nearby;
    api::RoutePoint pendingMark;
    void refreshMarks();
    std::optional<api::RouteNavigationState> live;
    std::shared_ptr<const api::RoutingResult> active;
    api::RouteDraft activeDraft;
    size_t activeIndex{};
    route::Tap tap;
    std::optional<Capture> press;
    std::optional<Position> dragPoint;
    Position insertion{};
    Point anchor{};
    Bounds panel{}, grip{};
    MeasureTool::Frame frame;
    std::vector<Button> buttons;
    widgets::OverlayBlock controls{1ULL << 45};
    bool reviewingResult() const { return result && result->hasValidatedRoute(); }
    void go(Page);
    void invalidate();
    void changed(api::Result<void> status = {});
    void check(bool automatic, unsigned options = 1, std::optional<size_t> leg = {});
    void applyProposal();
    void start(size_t leg = 0);
    void rejoin();
    void at(Point);
    Position position(Point) const;
    Point screen(Position) const;
    void append(api::RoutePoint);
    void input(std::string, std::string, std::function<void(std::string)>, bool numeric = false);
    void type(std::string);
    std::vector<Item> items();
    void console(widgets::OverlayPainter &, Bounds, bool) const;
};
} // namespace chart::app
