#pragma once
#include "../measure_tool.hpp"
#include "boat.hpp"
#include "../../ui_widgets/key_pad.hpp"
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
    std::string profileName;
    std::optional<api::RoutingProfile> boat; // From setup, which may know only some dimensions.
    bool boatReady{};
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
    // An incomplete boat only fills in the form.
    void useBoat(api::RoutingProfile profile, bool complete, route::Hull type, bool dimensionsInFeet) {
        profile.name = "My boat";
        boat = std::move(profile);
        boatReady = complete;
        hull = type;
        feet = dimensionsInFeet;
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
        home,
        edit,
        tools,
        library,
        saved,
        points,
        point,
        details,
        leg,
        marks,
        profiles,
        modes,
        boat,
        margins,
        issues,
        proposal,
        cautions,
        console,
        summary,
        overlap,
        confirmDelete,
        files,
        nearby,
        mark,
        confirmMark
    };
    struct Item {
        enum class Look { normal, primary, chosen, disabled };
        std::string title, icon;
        std::function<void()> action;
        Look look{};
        std::string value{};
        bool header{}; // Only the symbol, beside the title of a narrow panel.
    };
    enum class Keys { name, text, number, measure, speed };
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
    Page origin{Page::tools}, boatOrigin{Page::edit}; // Where the way back leads.
    bool visible{}, adding{}, proposal{}, accepted{}, searched{}, minimized{};
    Keys keys{};
    widgets::TextField entry;
    std::string placeholder; // What an empty entry stands for.
    std::size_t point{}, offset{}, issue{};
    std::size_t noteLine{}, nextNoteLine{}; // Of a charted note that is longer than the page.
    std::optional<size_t> repair;
    std::optional<api::RouteEditor> repaired;
    std::optional<api::RouteDraft> splitTail;
    std::vector<std::string> names;
    std::vector<api::RoutePoint> marks;
    std::vector<size_t> overlap;
    std::string notice, heading, detail, field, savedName;
    api::DraftRevision savedRevision{};
    api::RouteDraft savedCopy; // As last read or written, to notice unsaved work.
    std::optional<api::SavedDraft> picked; // Chosen in the library.
    std::function<void(std::string)> submit;
    std::optional<api::RoutingProfile> profile;
    // Only what is known. The form shows an estimate for the rest.
    route::BoatValues boatValues{};
    route::Hull hull{};
    api::RoutingProfile boatBase; // Keeps the settings that the form does not show.
    std::string boatName, boatKey;
    bool confirmed{}, feet{};
    // The calculation that waits for a boat, and the last one that ran.
    struct Check {
        bool automatic{};
        unsigned options{1};
        std::optional<std::size_t> leg{};
    };
    std::optional<Check> resume, previous;
    std::optional<double> boatValue(route::BoatField) const;
    std::string boatText(route::BoatField) const;
    std::string boatIcon() const;
    Item boatItem(std::string_view name, route::BoatField);
    void configure(const api::RoutingProfile &);
    void chooseBoat();
    void confirmProfile();
    std::vector<api::RoutePoint> nearby;
    api::RoutePoint pendingMark;
    void refreshMarks();
    std::size_t savedCount{};
    void reveal(api::Engine &);
    // Starts an empty route. The current one stays in the library.
    void begin();
    // Stores the current route, unless the library has it already.
    api::Result<void> keep();
    std::vector<api::RouteDraft> unsaved; // Waiting for the library to accept them.
    std::string freeName(std::string) const;
    static std::string today(); // An automatic name that needs no translation.
    void open(api::RouteDraft, std::string name = {}, api::DraftRevision = {});
    void place(bool on);
    bool hasFix() const;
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
    Page parent() const;
    void back();
    void invalidate();
    void changed(api::Result<void> status = {});
    void check(bool automatic, unsigned options = 1, std::optional<size_t> leg = {});
    void check(const Check &wanted) { check(wanted.automatic, wanted.options, wanted.leg); }
    void applyProposal();
    // Replaces positions that a boat cannot use by the water near them.
    void moveToWater();
    void start(size_t leg = 0);
    void rejoin();
    void at(Point);
    Position position(Point) const;
    Point screen(Position) const;
    void append(api::RoutePoint);
    void input(std::string, std::string, std::function<void(std::string)>, Keys = Keys::name);
    enum class FieldKey { cancel, apply, erase };
    void fieldKey(FieldKey);
    void useUnit(bool inFeet);
    void step(int direction);
    using Draw = std::function<void(Bounds, Item)>;
    void editField(widgets::OverlayPainter &, const Draw &button, std::uint32_t accent);
    std::vector<Item> items();
    void console(widgets::OverlayPainter &, Bounds, bool) const;
};
} // namespace chart::app
