/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/coordinates.hpp"
#include "core/daylight.hpp"
#include "navigation/state.hpp"
#include "portrayal/palette.hpp"
#include "render/overlays.hpp"
#include "ui_widgets/overlay_painter.hpp"
#include "ui_widgets/pointer.hpp"

#include <SDL.h>

#include <chrono>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace chart {

// Where and when a person went over the side.
struct ManOverboardMark {
    UtcTime pressed{};
    // Empty until somebody sets it on the chart, when there was no usable GPS position.
    std::optional<GeoPoint> position{};
    // Age of an old or lost GPS position. Zero for a current one, or a place set on the chart.
    std::chrono::seconds fixAge{};

    bool operator==(const ManOverboardMark&) const = default;
};

// A button that marks the boat's position at the moment it is touched, then a
// panel that leads back to it. A tap, a hold and a key all work. Nothing moves or
// removes a mark by accident: pressing again only shows it, and ending asks first.
// Coordinates are logical pixels, and boxes run from north-west to south-east
// with south as the top.
class ManOverboard {
public:
    using Clock = navigation::Clock;

    static constexpr double buttonSize = 48;
    // Other plotters want the button held, so holding this one works as well.
    static constexpr std::chrono::milliseconds holdTime{800};
    // An older GPS position would mislead more than it helps.
    static constexpr std::chrono::seconds maximumFixAge{120};

    struct Frame {
        Point size{};
        View view{};
        ChartPalette palette{ChartPalette::day};
        // The panel ends here. Below are the piano, a toolbar or the status bar.
        double bottom{};
        // Height of the buttons, relative to the text on them.
        double buttonScale{1};
        // False hides every control, for menus, snapshots and batch renders.
        bool allow{};

        bool operator==(const Frame&) const = default;
    };
    enum class Action { none, mark, show, move, back, end, remove };

    [[nodiscard]] const std::optional<ManOverboardMark>& mark() const { return mark_; }
    [[nodiscard]] bool active() const { return mark_.has_value(); }
    // The next tap on the chart sets the position.
    [[nodiscard]] bool placing() const { return stage_ == Stage::placing; }
    // Continues with the mark of an earlier session.
    void restore(ManOverboardMark mark, Clock::time_point now = Clock::now(), UtcTime utc = utcNow());

    // Ctrl+Space or Pause, the keys of OpenCPN. They work under every menu and editor.
    [[nodiscard]] static bool shortcut(const SDL_Event& event);
    bool handle(const SDL_Event& event, Clock::time_point now = Clock::now(), UtcTime utc = utcNow());
    // A press owns its pointer, and all others, until it is released.
    [[nodiscard]] bool capturing() const { return press_.has_value(); }
    // Esc asks to end, for when no other control wants the key.
    bool escape(const SDL_Event& event);
    // Sets the position at a tap on the chart. False unless it waits for one.
    bool place(Point tap);
    // True asks for another frame, for a new vessel state, a completed hold or the clock.
    bool tick(const navigation::Snapshot& vessel, Clock::time_point now = Clock::now());
    // The time until tick() has something to do without any event.
    [[nodiscard]] std::optional<std::chrono::milliseconds> wait(Clock::time_point now = Clock::now()) const;

    // Once, after the button, Show or a restart: close what covers the chart and frame the mark.
    [[nodiscard]] bool takeShow() { return std::exchange(show_, false); }
    // The view with the boat and the mark inside this part of the window. Unless
    // forced, it stays as it is while both are in there at a useful scale.
    [[nodiscard]] View framed(View view, Point size, const Bounds& area, bool force) const;

    // Once a frame. The panel comes first, because other controls stay clear of
    // it. They then leave a place for the button.
    void layout(Frame frame);
    void placeButton(const Bounds& area);
    [[nodiscard]] double height() const { return panel_.valid() ? frame_.bottom - panel_.south : 0; }
    [[nodiscard]] Bounds panel() const { return panel_; }
    [[nodiscard]] Bounds button() const { return button_; }
    [[nodiscard]] Bounds control(Action action) const;
    // Text rows of the panel below its title.
    [[nodiscard]] std::vector<std::string> rows() const;
    [[nodiscard]] std::string elapsedText() const;
    // Degrees that the bow has to turn to starboard, or negative to port. Empty when nothing shows the bow.
    [[nodiscard]] std::optional<double> turn() const { return way_ ? way_->turn : std::nullopt; }

    struct Drawing {
        OverlayBatch ui;
        OverlayBatch chart;
    };
    std::optional<Drawing> draw();
    // The renderer had no room. Every later frame tries again.
    void reject() {
        painted_.reset();
        line_.reset();
    }
    void presented(std::span<const OverlayId> unavailable);

private:
    enum class Stage { idle, shown, placing, ending };
    enum class Role { warning, heading, prompt, position, detail };
    struct Row {
        Role role;
        std::string text;
    };
    struct Press {
        Action action{}; // None once the press can no longer act.
        widgets::PointerOwner owner;
        Point position;
        Clock::time_point since;
        ManOverboardMark mark; // As it was when the finger came down.
    };
    struct Control {
        Bounds area;
        Action action;
        const char* label{""};
    };
    // The way from the boat to the mark. Empty without a current fix or a position.
    struct Way {
        GeoPoint boat;
        Geodesic route;
        std::optional<double> turn;
    };
    using Painted = std::tuple<Frame, std::optional<ManOverboardMark>, Stage, long long, std::optional<GeoPoint>,
                               std::optional<double>, Bounds, Action>;

    [[nodiscard]] ManOverboardMark capture(Clock::time_point now, UtcTime utc) const;
    void start(ManOverboardMark mark, Clock::time_point since);
    void activate(Action action);
    void setStage(Stage stage);
    [[nodiscard]] Action hit(Point position) const;
    [[nodiscard]] bool over(const Press& press) const;
    void updateWay(Clock::time_point now);
    [[nodiscard]] std::vector<Row> panelRows() const;
    void placePanel();
    [[nodiscard]] OverlayBatch drawControls();
    [[nodiscard]] OverlayBatch drawLine();

    std::optional<ManOverboardMark> mark_;
    Stage stage_{Stage::idle};
    Clock::time_point since_{};
    long long seconds_{};
    navigation::Snapshot vessel_{};
    std::optional<Way> way_;
    bool show_{};

    Frame frame_;
    Bounds panel_, button_;
    std::vector<Control> controls_;
    std::vector<std::pair<Bounds, Row>> rows_;
    std::optional<Press> press_;
    bool undrawn_{};

    std::optional<Painted> painted_;
    // The line belongs to the chart and the controls to the screen, with distinct ids in one block.
    static constexpr auto firstLine = std::numeric_limits<OverlayId>::max() - 12'000;
    widgets::OverlayBlock lineOverlays_{firstLine};
    widgets::OverlayBlock controlOverlays_{firstLine + 2};
    std::optional<std::tuple<GeoPoint, GeoPoint, double, ChartPalette>> line_;
};

// The mark of the last session, kept beside its last view until it is ended. Once
// they return, a write and a removal survive a power cut.
[[nodiscard]] std::optional<ManOverboardMark> readManOverboard(const std::filesystem::path& cacheDirectory);
void writeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& mark);
// Leaves a mark that another viewer has started since.
void removeManOverboard(const std::filesystem::path& cacheDirectory, const ManOverboardMark& ended);
// For the log: time, position and where it came from.
[[nodiscard]] std::string describe(const ManOverboardMark& mark);

} // namespace chart
