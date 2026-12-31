/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/palette.hpp>
#include <chart_api/chart/drawing.hpp>
#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

#include <SDL.h>

#include <deque>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace chart::widgets {

// Buttons for a screen without a keyboard or mouse: zoom, a menu of the
// application's shortcuts, and a keypad for numbers. Every button types the
// matching key, so a command has one implementation for both.
class TouchControls {
public:
    static constexpr double buttonSize = 48;
    // Side of a round button at another scale, in a window of this size.
    [[nodiscard]] static double buttonSide(Point size, double scale);
    // Room of the three buttons between these edges, a column or else a row.
    // Empty without room for either.
    [[nodiscard]] static Bounds buttonArea(Point size, double top, double bottom, double scale);

    struct Tile {
        // SDLK_UNKNOWN asks the application to quit.
        SDL_Keycode key{};
        Uint16 modifiers{};
        std::string title;
        std::string value{}; // Current state below the symbol, in any language.
        bool enabled{true};
        // Settings with several states keep the menu open to show the next one.
        bool stay{};
        // Stands for the title, which the header shows while the tile is pressed or under the mouse.
        std::string symbol{};
        std::string state{};      // Current state in words, beside the title in the header.
        std::optional<bool> on{}; // Lights up a switch.
        int group{};              // Groups start on a new row.
        bool named{};             // A wide tile with the title below its symbol.

        bool operator==(const Tile&) const = default;
    };
    struct Labels {
        std::string menu{"Menu"}, cancel{"Cancel"}, apply{"Apply"}, hint{};

        bool operator==(const Labels&) const = default;
    };
    struct Frame {
        Point size{};
        ChartPalette palette{ChartPalette::day};
        // Free area at the right edge for the round buttons.
        double top{}, bottom{};
        // The lower edge of the menu and keypad. Only the status bar stays visible below it.
        double sheetBottom{};
        // Size of the buttons, relative to the text on them.
        double buttonScale{1};
        // A new magnification changes the size without a new window, and keeps the menu.
        double magnification{1};
        bool allow{}; // False hides every control.
        bool zoom{};  // False leaves only what is already open.
        std::vector<Tile> tiles{};
        // Text being edited. The keypad stays open while it is not empty.
        std::string editor{};
        Labels labels{};

        bool operator==(const Frame&) const = default;
    };

    void layout(Frame frame);
    // A map gesture that is under way keeps fingers that land on the round buttons.
    bool handle(const SDL_Event& event, bool mapGesture = false);
    // The next key press to pass to the application.
    std::optional<SDL_Event> takeInput();
    [[nodiscard]] bool menuOpen() const { return visible_ && menu_; }
    [[nodiscard]] bool keypadOpen() const { return visible_ && !frame_.editor.empty(); }
    [[nodiscard]] bool capturing() const { return press_.has_value(); }
    // Boxes of the round buttons, for neighbouring controls. Empty while hidden.
    [[nodiscard]] Bounds buttons() const { return buttons_; }
    // Box of the menu tile for this key. Empty while the menu is closed.
    [[nodiscard]] Bounds tile(SDL_Keycode key, Uint16 modifiers = 0) const;
    std::optional<OverlayBatch> draw();
    void presented(std::span<const OverlayId> unavailable);
    OverlayBatch reject();

private:
    enum class Icon { none, plus, minus, menu, close, erase };
    struct Control {
        enum class Kind { key, text, toggleMenu } kind{};
        Bounds area;
        Icon icon{};
        std::string label{}, value{};
        SDL_Keycode key{};
        Uint16 modifiers{};
        bool enabled{true}, stay{}, primary{};
        std::string symbol{}, state{};
        std::optional<bool> on{};
        bool named{};
    };
    struct Press {
        std::optional<std::size_t> control;
        std::optional<Finger> finger;
        Point start;
        std::uint32_t time{};
    };

    void arrange();
    void arrangeMenu();
    void arrangeKeypad();
    void arrangeButtons();
    void setMenu(bool open);
    void activate(const Control& control);
    [[nodiscard]] std::optional<std::size_t> hit(Point position) const;
    void explain(std::optional<std::size_t> control);

    Frame frame_;
    bool visible_{}, menu_{};
    Bounds sheet_, buttons_;
    std::vector<Control> controls_;
    std::optional<Press> press_;
    std::optional<std::size_t> explained_; // The menu header names this control.
    std::deque<SDL_Event> input_;
    OverlayBlock overlays_{std::numeric_limits<OverlayId>::max() - 11'000};
    bool redraw_{}, ready_{};
};

} // namespace chart::widgets
