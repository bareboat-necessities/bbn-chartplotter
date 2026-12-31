#pragma once
#include <chart_api/chart/widgets/pointer.hpp>
#include <chart_api/chart/widgets/shapes.hpp>
#include <array>
#include <cmath>

namespace chart::route {
inline constexpr std::array directions{Point{0, 1},
                                       Point{0, -1},
                                       Point{1, 0},
                                       Point{-1, 0},
                                       Point{0.7071, 0.7071},
                                       Point{-0.7071, 0.7071},
                                       Point{0.7071, -0.7071},
                                       Point{-0.7071, -0.7071}};
inline constexpr double gripSize = 48, stemLength = 54;
inline Point gripCenter(Point p, std::size_t i) {
    return {p.x + directions[i].x * stemLength, p.y + directions[i].y * stemLength};
}
template <class Fits> std::size_t direction(Point p, std::optional<std::size_t> previous, Fits fits) {
    for (bool clear : {true, false}) {
        if (previous && fits(gripCenter(p, *previous), clear))
            return *previous;
        for (std::size_t i = 0; i < directions.size(); ++i)
            if (fits(gripCenter(p, i), clear))
                return i;
    }
    return previous.value_or(0);
}

// Observe chart taps without capturing them. The map still receives the entire
// sequence for panning and pinch. A second contact disarms placement until up.
class Tap {
    std::optional<widgets::PointerOwner> owner;
    Point start{};

  public:
    void cancel() { owner.reset(); }
    bool released(const widgets::PointerEvent &event, bool mapBusy) {
        using Phase = widgets::PointerEvent::Phase;
        if (event.phase == Phase::down) {
            if (owner || mapBusy || !event.primary())
                cancel();
            else {
                owner.emplace(event);
                start = event.position;
            }
        } else if (owner) {
            auto step = owner->follow(event);
            using Step = widgets::PointerOwner::Step;
            if (step == Step::other || step == Step::lost ||
                std::hypot(start.x - event.position.x, start.y - event.position.y) > (event.finger ? 12 : 4))
                cancel();
            else if (step == Step::up) {
                cancel();
                return true;
            }
        }
        return false;
    }
};
} // namespace chart::route
