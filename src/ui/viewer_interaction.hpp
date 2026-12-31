/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/camera.hpp>
#include <chart_api/chart/engine.hpp>
#include <chart_api/chart/adapters/window_scale.hpp>
#include <chart_api/chart/widgets/pointer.hpp>

#include <SDL.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <iostream>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace chart::app {

struct Sdl {
    Sdl() {
        SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
        SDL_SetHint(SDL_HINT_MOUSE_TOUCH_EVENTS, "0");
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            throw std::runtime_error(SDL_GetError());
        }
    }
    ~Sdl() { SDL_Quit(); }
};

struct Finger {
    SDL_TouchID device;
    SDL_FingerID id;
    Point position;
};

inline Point midpoint(Point a, Point b) {
    return {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5};
}

inline double distance(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y);
}

class Interaction {
public:
    Interaction(SDL_Window* window, chart::Bounds home, bool exactView, bool fixedSnapshot,
                std::optional<chart::View> savedHome, double initialRotation, double initialTilt,
                bool reliefEnabled, chart::ReliefStyle reliefStyle, chart_api::chart::EngineOptions config = {})
        : window_(window), home_(home), savedHome_(savedHome), initialRotation_(initialRotation),
          initialTilt_(initialTilt), engine_(chart_api::chart::Engine::create(std::move(config)).value()),
          exactView_(exactView), fixedSnapshot_(fixedSnapshot) {
        if (auto result=engine_->start(); !result) throw std::runtime_error(result.error().message);
        navigation_.setReliefStyle(reliefStyle);
        navigation_.setReliefEnabled(reliefEnabled);
        if (savedHome_) savedHome_->relief = reliefStyle;
        fitHome(windowSize(window_));
    }

    enum class Action { none, redraw, resize, navigate, palette, pick, nextPick,
                        clearPick, associations, quit };

    void setHome(chart::Bounds home, bool fit) {
        home_ = home;
        if (fit) {
            fitHome(windowSize(window_));
        }
    }

    // Fit the home area this much larger than the window. A saved home view
    // needs no such factor, because its scale is in logical pixels.
    // Each Home asks for it, because layers and magnification change it.
    void setHomeEnlargement(std::function<double(const chart::View&)> enlargement, bool fit) {
        homeEnlargement_ = std::move(enlargement);
        if (fit) fitHome(windowSize(window_));
    }

    Action handle(const SDL_Event& event) {
        if (event.type == SDL_QUIT) {
            return Action::quit;
        }
        if (event.type == SDL_WINDOWEVENT) {
            return windowEvent(event.window.event);
        }
        if (event.type == SDL_KEYDOWN) {
            return key(event.key.keysym.sym, event.key.repeat != 0);
        }
        if (event.type == SDL_MOUSEBUTTONDOWN && event.button.which != SDL_TOUCH_MOUSEID && !dragButton_ &&
            (event.button.button == SDL_BUTTON_LEFT || event.button.button == SDL_BUTTON_RIGHT) &&
            fingers_.empty()) {
            dragButton_ = event.button.button;
            if (dragButton_ == SDL_BUTTON_LEFT) {
                mouseDown_ = Point{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
            }
            return Action::none;
        }
        if (event.type == SDL_MOUSEBUTTONUP && event.button.which != SDL_TOUCH_MOUSEID &&
            event.button.button == dragButton_) {
            dragButton_ = 0;
            const Point position{static_cast<double>(event.button.x), static_cast<double>(event.button.y)};
            const auto down = std::exchange(mouseDown_, std::nullopt);
            if (down && distance(*down, position) <= tapSlop) {
                pickPosition_ = position;
                pickedByFinger_ = false;
                return Action::pick;
            }
            return Action::none;
        }
        if (event.type == SDL_MOUSEMOTION && event.motion.which != SDL_TOUCH_MOUSEID &&
            dragButton_ && (event.motion.state & SDL_BUTTON(dragButton_))) {
            Point motion{static_cast<double>(event.motion.xrel), static_cast<double>(event.motion.yrel)};
            if (mouseDown_) {
                const Point position{static_cast<double>(event.motion.x), static_cast<double>(event.motion.y)};
                if (distance(*mouseDown_, position) <= tapSlop) return Action::none;
                motion = {position.x - mouseDown_->x, position.y - mouseDown_->y};
                mouseDown_.reset();
            }
            if (dragButton_ == SDL_BUTTON_RIGHT) {
                orientDrag(motion);
            } else {
                navigation_.panByPixels(motion);
            }
            return Action::navigate;
        }
        if (event.type == SDL_MOUSEWHEEL && event.wheel.which != SDL_TOUCH_MOUSEID && fingers_.empty()) {
            const double sign = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0 : 1.0;
            const double steps = sign * event.wheel.preciseY;
            if (steps != 0.0) {
                navigation_.zoomAt(widgets::wheelPosition(event.wheel), std::exp2(steps * 0.25));
                return Action::navigate;
            }
        }
        if (event.type == SDL_FINGERDOWN || event.type == SDL_FINGERUP || event.type == SDL_FINGERMOTION) {
            return touch(event.tfinger);
        }
        return Action::none;
    }

    // The logical pixels changed, not the window.
    chart_api::chart::Engine& engine() {return *engine_;}
    void rescale() { navigation_.setViewport(windowSize(window_)); }
    void track(View view) { navigation_.restore(view, navigation_.viewport()); }
    chart::View view() const { return navigation_.view(); }
    [[nodiscard]] Point viewport() const { return navigation_.viewport(); }
    void useChartScale(std::uint32_t denominator) {
        if (denominator == 0) return;
        (void)navigation_.setScale(denominator);
    }
    void setReliefStyle(chart::ReliefStyle style) {
        if (savedHome_) savedHome_->relief = style;
        navigation_.setReliefStyle(style);
    }
    Point pickPosition() const { return pickPosition_; }
    [[nodiscard]] bool pickedByFinger() const { return pickedByFinger_; }
    [[nodiscard]] bool navigating() const { return dragButton_ || !fingers_.empty(); }
    void cancelGesture() {
        dragButton_ = 0;
        mouseDown_.reset();
        touchDown_.reset();
        fingers_.clear();
    }

private:
    static constexpr double tapSlop = 5;
    // A fingertip rolls while it taps. The map catches up once it is a drag.
    static constexpr double fingerSlop = 12;

    void fitHome(Point viewport) {
        if (savedHome_) {
            navigation_.restore(*savedHome_, viewport);
        } else {
            navigation_.fit(home_, viewport, exactView_ ? 1.0 : 0.88, initialRotation_, initialTilt_);
            const auto enlargement = homeEnlargement_ ? homeEnlargement_(navigation_.view()) : 1;
            if (enlargement > 1) navigation_.zoomAt({viewport.x * .5, viewport.y * .5}, enlargement);
        }
        navigation_.rememberHome();
    }

    void orientDrag(Point motion) {
        const auto viewport = navigation_.viewport();
        navigation_.orient(180.0 * motion.x / viewport.x, -90.0 * motion.y / viewport.y,
                           {viewport.x * 0.5, viewport.y * 0.5});
    }

    Action windowEvent(Uint8 event) {
        switch (event) {
        case SDL_WINDOWEVENT_CLOSE:
            return Action::quit;
        case SDL_WINDOWEVENT_FOCUS_LOST:
            dragButton_ = 0;
            mouseDown_.reset();
            touchDown_.reset();
            fingers_.clear();
            return Action::none;
        case SDL_WINDOWEVENT_SIZE_CHANGED:
        case SDL_WINDOWEVENT_DISPLAY_CHANGED:
        case SDL_WINDOWEVENT_RESTORED:
        case SDL_WINDOWEVENT_MAXIMIZED:
            if (fixedSnapshot_) {
                fitHome(windowSize(window_));
            } else {
                navigation_.setViewport(windowSize(window_));
            }
            return Action::resize;
        case SDL_WINDOWEVENT_EXPOSED:
            return Action::redraw;
        default:
            return Action::none;
        }
    }

    Action key(SDL_Keycode pressed, bool repeat) {
        const auto viewport = navigation_.viewport();
        const Point center{viewport.x * 0.5, viewport.y * 0.5};
        const double step = std::min(viewport.x, viewport.y) * 0.12;
        switch (pressed) {
        case SDLK_ESCAPE:
            return repeat ? Action::none : Action::quit;
        case SDLK_F11:
            if (repeat) {
                return Action::none;
            }
            if (SDL_SetWindowFullscreen(window_,
                    SDL_GetWindowFlags(window_) & SDL_WINDOW_FULLSCREEN_DESKTOP ? 0 :
                    SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) {
                std::cerr << "Fullscreen unavailable: " << SDL_GetError() << '\n';
                return Action::none;
            }
            navigation_.setViewport(windowSize(window_));
            return Action::resize;
        case SDLK_HOME:
            fitHome(viewport);
            break;
        case SDLK_MINUS:
        case SDLK_KP_MINUS:
            navigation_.zoomOut();
            break;
        case SDLK_EQUALS:
        case SDLK_PLUS:
        case SDLK_KP_PLUS:
            navigation_.zoomIn();
            break;
        case SDLK_LEFT:
            navigation_.panByPixels({step, 0.0});
            break;
        case SDLK_RIGHT:
            navigation_.panByPixels({-step, 0.0});
            break;
        case SDLK_UP:
            navigation_.panByPixels({0.0, step});
            break;
        case SDLK_DOWN:
            navigation_.panByPixels({0.0, -step});
            break;
        case SDLK_q:
            navigation_.orient(-15, 0, center);
            break;
        case SDLK_e:
            navigation_.orient(15, 0, center);
            break;
        case SDLK_w:
            navigation_.orient(0, 5, center);
            break;
        case SDLK_s:
            navigation_.orient(0, -5, center);
            break;
        case SDLK_r: {
            const auto view = navigation_.view();
            navigation_.orient(-view.rotation, -view.tilt, center);
            break;
        }
        case SDLK_p:
            return repeat ? Action::none : Action::palette;
        case SDLK_TAB:
            return repeat ? Action::none : Action::nextPick;
        case SDLK_DELETE:
            return repeat ? Action::none : Action::clearPick;
        case SDLK_a:
            return repeat ? Action::none : Action::associations;
        default:
            return Action::none;
        }
        return Action::navigate;
    }

    Action touch(const SDL_TouchFingerEvent& event) {
        if (event.touchId == SDL_MOUSE_TOUCHID || !std::isfinite(event.x) || !std::isfinite(event.y) ||
            (!fingers_.empty() && fingers_.front().device != event.touchId)) {
            return Action::none;
        }
        const auto current = std::ranges::find_if(fingers_, [&](const Finger& finger) {
            return finger.device == event.touchId && finger.id == event.fingerId;
        });
        const auto viewport = navigation_.viewport();
        const Point position{event.x, event.y};
        auto pixels = [&](Point normalized) {
            return Point{normalized.x * viewport.x, normalized.y * viewport.y};
        };
        if (event.type == SDL_FINGERDOWN) {
            dragButton_ = 0;
            mouseDown_.reset();
            if (current == fingers_.end()) {
                if (fingers_.empty()) touchDown_ = position;
                else touchDown_.reset();
                fingers_.push_back({event.touchId, event.fingerId, position});
            }
            return Action::none;
        }
        if (current == fingers_.end()) {
            return Action::none;
        }
        if (event.type == SDL_FINGERUP) {
            fingers_.erase(current);
            const auto down = std::exchange(touchDown_, std::nullopt);
            if (down && fingers_.empty() && distance(pixels(*down), pixels(position)) <= fingerSlop) {
                pickPosition_ = pixels(position);
                pickedByFinger_ = true;
                return Action::pick;
            }
            return Action::none;
        }
        if (fingers_.size() == 1) {
            const auto previous = touchDown_.value_or(current->position);
            current->position = position;
            if (touchDown_ && distance(pixels(previous), pixels(position)) <= fingerSlop) return Action::none;
            touchDown_.reset();
            navigation_.panByPixels(pixels({position.x - previous.x, position.y - previous.y}));
            return Action::navigate;
        }

        if (fingers_.size() >= 3) {
            const auto previous = current->position;
            current->position = position;
            if (current >= fingers_.begin() + 3) return Action::none;
            // SDL reports one finger per event. This is the change in the
            // centroid of the first three fingers, even during staggered motion.
            orientDrag(pixels({(position.x - previous.x) / 3.0, (position.y - previous.y) / 3.0}));
            return Action::navigate;
        }

        const auto first = pixels(fingers_[0].position);
        const auto second = pixels(fingers_[1].position);
        current->position = position;
        const auto movedFirst = pixels(fingers_[0].position);
        const auto movedSecond = pixels(fingers_[1].position);
        const double before = distance(first, second);
        const double after = distance(movedFirst, movedSecond);
        constexpr double pinchThreshold = 8.0;
        const double factor = before > pinchThreshold && after > pinchThreshold ? before / after : 1.0;
        navigation_.transform(factor, midpoint(first, second), midpoint(movedFirst, movedSecond));
        return Action::navigate;
    }

    SDL_Window* window_;
    chart::Bounds home_;
    std::optional<chart::View> savedHome_;
    double initialRotation_, initialTilt_;
    std::function<double(const chart::View&)> homeEnlargement_;
    std::unique_ptr<chart_api::chart::Engine> engine_;
    chart_api::chart::Actions& navigation_ = engine_->actions();
    bool exactView_{};
    bool fixedSnapshot_{};
    Uint8 dragButton_{};
    std::optional<Point> mouseDown_;
    std::optional<Point> touchDown_;
    Point pickPosition_;
    bool pickedByFinger_{};
    std::vector<Finger> fingers_;
};

} // namespace chart::app
