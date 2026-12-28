#pragma once
#include "../measure_tool.hpp"
#include <algorithm>
#include <chart_api/chart/chartplotter.hpp>
#include <chart_api/chart/coordinates.hpp>
#include <chart_api/chart/language.hpp>
#include <chart_api/chart/presentation.hpp>
#include <format>
#include <functional>

namespace chart::app {
namespace api = chart_api::chart;
class RoutePlanner {
    using Position = api::GeoPosition;
    api::RouteEditor editor;
    double total{};
    Geodesic last{};
    void measure();
    std::string profileName = "default";
    std::optional<api::RoutingProfile> boat;
    api::Result<api::RoutingProfile> selectedProfile(api::Engine &) const;
    std::size_t segment{};
    api::RoutingMode mode{api::RoutingMode::balanced};
    bool guiding{};

    std::chrono::steady_clock::time_point refresh{};
    static constexpr std::array<std::string_view, 9> modes{"Balanced",       "Distance",    "Fewest turns",
                                                           "Fastest",        "Clearance",   "Fairways",
                                                           "Avoid openings", "Avoid locks", "Least delay"};
    std::optional<api::RoutingTask> task;
    std::optional<api::Operation> expiry;
    std::shared_ptr<const api::RoutingResult> result;
    std::size_t selected{}, count{};
    static constexpr api::OverlayId base = 1ULL << 46;

    GeodesicView geodesics;
    std::vector<OverlayScreenPath> screenLeg(Position from, Position to) const;
    void draw(api::Engine &, std::string, bool preview = false);

  public:
    void useBoat(api::RoutingProfile profile) {
        profile.name = "My boat";
        boat = std::move(profile);
    }
    void preview(api::Engine &, const std::filesystem::path &);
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
    enum class Edit { undo, redo, reverse, removeLast, validate, useRoute };
    void edit(api::Engine &, Edit);
    bool review(api::Engine &, bool);
    void inspect(api::Engine &, int, bool);
    void show(api::Engine &);
    void convert(api::Engine &, std::span<const GeoPoint>);
    void hide(api::Engine &);
    bool handle(api::Engine &, const SDL_Event &, Point, bool busy);
    bool chartTap(const SDL_Event &, Point, bool busy);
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
    api::DraftRevision savedRevision{};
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
    widgets::OverlayBlock controls{1ULL << 44};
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
    enum class FieldKey { cancel, apply, erase };
    void fieldKey(FieldKey);
    void type(std::string_view);
    std::vector<Item> items();
    void console(widgets::OverlayPainter &, Bounds, bool) const;
};
} // namespace chart::app
