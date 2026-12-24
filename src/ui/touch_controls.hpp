/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/palette.hpp"
#include "render/overlays.hpp"

#include <SDL.h>

#include <deque>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace chart::app {

// Buttons for a screen without a keyboard or mouse: zoom, a menu of the viewer's
// shortcuts, and a keypad for depths. Every button types the matching key, so a
// command has one implementation for both. Coordinates are logical pixels, and
// boxes run from north-west to south-east with south as the top.
class TouchControls {
public:
    static constexpr double buttonSize = 48;

    struct Tile {
        // SDLK_UNKNOWN asks the viewer to quit.
        SDL_Keycode key{};
        Uint16 modifiers{};
        std::string title;
        std::string value{}; // Current state, below the title.
        bool enabled{true};
        // Settings with several states keep the menu open to show the next one.
        bool stay{};

        bool operator==(const Tile&) const = default;
    };
    struct Frame {
        Point size{};
        ChartPalette palette{ChartPalette::day};
        // Free chart area at the right edge, between the indicators and the lower panels.
        double top{}, bottom{};
        // The lower edge of the menu and keypad. Only the status bar stays visible below it.
        double sheetBottom{};
        bool allow{}; // False hides every control.
        bool zoom{};  // False leaves only what is already open.
        std::vector<Tile> tiles{};
        // Text being edited. The keypad stays open while it is not empty.
        std::string editor{};

        bool operator==(const Frame&) const = default;
    };

    void layout(Frame frame);
    // A map gesture that is under way keeps fingers that land on the round buttons.
    bool handle(const SDL_Event& event, bool mapGesture = false);
    // The next key press to pass to the viewer.
    std::optional<SDL_Event> takeInput();
    [[nodiscard]] bool menuOpen() const { return visible_ && menu_; }
    [[nodiscard]] bool keypadOpen() const { return visible_ && !frame_.editor.empty(); }
    [[nodiscard]] bool capturing() const { return press_.has_value(); }
    // Boxes of the chart buttons, for neighbouring controls. Empty while hidden.
    [[nodiscard]] Bounds buttons() const { return buttons_; }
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
    };
    using Finger = std::pair<SDL_TouchID, SDL_FingerID>;
    struct Press {
        std::optional<std::size_t> control;
        std::optional<Finger> finger;
        Point start;
    };

    void arrange();
    void arrangeMenu();
    void arrangeKeypad();
    void arrangeButtons();
    void setMenu(bool open);
    void activate(const Control& control);
    [[nodiscard]] std::optional<std::size_t> hit(Point position) const;

    Frame frame_;
    bool visible_{}, menu_{};
    Bounds sheet_, buttons_;
    std::vector<Control> controls_;
    std::optional<Press> press_;
    std::deque<SDL_Event> input_;
    std::size_t rendered_{};
    bool redraw_{}, ready_{};
};

} // namespace chart::app
