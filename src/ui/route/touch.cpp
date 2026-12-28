#include "../../ui_widgets/panel_colors.hpp"
#include "planner.hpp"
#include <algorithm>

namespace chart::app {
using ui::tr;
using widgets::contains;
namespace {
constexpr double hitRadius = route::gripSize / 2;
Bounds square(Point p, double r) {
    return {p.x - r, p.y - r, p.x + r, p.y + r};
}
double separation(Point a, Point b) {
    return std::hypot(a.x - b.x, a.y - b.y);
}
} // namespace

Point RoutePlanner::screen(Position p) const {
    return ChartCoordinates(frame.view, frame.size, frame.size).screenAtGeo({p.longitude, p.latitude});
}
RoutePlanner::Position RoutePlanner::position(Point p) const {
    auto geo = toGeographic(ChartCoordinates(frame.view, frame.size, frame.size).projectedAtScreen(p));
    return {geo.latitude, geo.longitude};
}
std::vector<OverlayScreenPath> RoutePlanner::screenLeg(Position from, Position to) const {
    const ChartCoordinates camera(frame.view, frame.size, frame.size);
    std::vector<OverlayScreenPath> lines;
    auto leg = geodesics.route(std::array{from, to});
    for (const auto &piece : leg.paths) {
        // Match the chart renderer: choose one world copy per piece, not per vertex.
        Bounds bounds;
        for (auto vertex : piece)
            bounds.include(toProjected(vertex));
        auto center = bounds.center();
        double shift = nearestWorldCopy(center, frame.view.center.x).x - center.x;
        for (size_t i = 0; i < piece.size(); ++i) {
            auto projected = toProjected(piece[i]);
            projected.x += shift;
            auto pixel = camera.screenAtProjected(projected);
            if (i == 0) {
                if (!lines.empty() && lines.back().points.back() == pixel)
                    continue;
                lines.emplace_back();
            }
            lines.back().points.push_back(pixel);
        }
    }
    return lines;
}
void RoutePlanner::at(Point p) {
    if (adding && page == Page::edit) {
        nearby.clear();
        for (auto &mark : marks)
            if (separation(p, screen(mark.position)) <= hitRadius)
                nearby.push_back(mark);
        if (!nearby.empty()) {
            insertion = position(p);
            go(Page::nearby);
        } else
            append({position(p)});
        return;
    }
    auto &path = editor.points();
    overlap.clear();
    for (size_t i = 0; i < path.size(); ++i)
        if (separation(screen(path[i]), p) <= hitRadius)
            overlap.push_back(i);
    if (!overlap.empty()) {
        point = overlap.front();
        go(overlap.size() > 1 ? Page::overlap : Page::point);
        return;
    }
    double best = hitRadius;
    for (size_t i = 1; i < path.size(); ++i) {
        for (const auto &line : screenLeg(path[i - 1], path[i])) {
            for (size_t k = 1; k < line.points.size(); ++k) {
                auto a = line.points[k - 1], b = line.points[k];
                double x = b.x - a.x, y = b.y - a.y;
                if (x * x + y * y == 0)
                    continue;
                double t = std::clamp(((p.x - a.x) * x + (p.y - a.y) * y) / (x * x + y * y), 0., 1.);
                Point nearest{a.x + t * x, a.y + t * y};
                double d = separation(nearest, p);
                if (d < best) {
                    best = d;
                    segment = i - 1;
                    insertion = position(nearest);
                }
            }
        }
    }
    go(best < hitRadius ? Page::leg : Page::edit);
}
void RoutePlanner::cancel() {
    tap.cancel();
    press.reset();
    dragPoint.reset();
}
bool RoutePlanner::handle(api::Engine &e, const SDL_Event &event, Point size, bool busy) {
    if (!visible)
        return false;
    if (event.type == SDL_WINDOWEVENT &&
        (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST || event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
         event.window.event == SDL_WINDOWEVENT_HIDDEN)) {
        cancel();
        return false;
    }
    if (submit) {
        if (event.type == SDL_TEXTINPUT) {
            type(event.text.text);
            return true;
        }
        if (event.type == SDL_KEYDOWN) {
            switch (event.key.keysym.sym) {
            case SDLK_ESCAPE:
                fieldKey(FieldKey::cancel);
                break;
            case SDLK_RETURN:
                fieldKey(FieldKey::apply);
                break;
            case SDLK_BACKSPACE:
                fieldKey(FieldKey::erase);
                break;
            default:
                break;
            }
            return true;
        }
    } else if (event.type == SDL_KEYDOWN && event.key.keysym.sym == SDLK_ESCAPE) {
        if (page == Page::edit)
            hide(e);
        else
            changed();
        return true;
    }
    auto input = widgets::pointerEvent(event, size);
    if (!input || !panel.valid())
        return false;
    using Phase = widgets::PointerEvent::Phase;
    auto p = input->position;
    if (press) {
        using Step = widgets::PointerOwner::Step;
        auto step = press->owner.follow(*input);
        if (step == Step::lost || step == Step::other) {
            cancel();
            return true;
        }
        auto origin = press->start;
        press->moved |= separation(p, origin) > 5;
        if (press->drag && press->moved)
            dragPoint = position({anchor.x + p.x - origin.x, anchor.y + p.y - origin.y});
        if (step == Step::up) {
            auto capture = std::exchange(press, {});
            auto target = std::exchange(dragPoint, {});
            if (capture->drag && target) {
                if (page == Page::leg)
                    changed(editor.insert(segment + 1, *target));
                else
                    changed(editor.move(point, *target));
            } else if (!capture->moved && capture->action)
                capture->action();
            else if (capture->moved && !capture->drag && std::abs(p.y - origin.y) > 32 && !submit) {
                if (p.y > origin.y)
                    offset = offset > 4 ? offset - 4 : 0;
                else
                    offset += 4;
            }
            buttons.clear();
            grip = {};
        }
        return true;
    }
    if (input->phase == Phase::down && input->primary() && !busy) {
        bool drag = grip.valid() && contains(grip, p);
        if (drag || contains(panel, p)) {
            tap.cancel();
            press = Capture{widgets::PointerOwner(*input), p, {}, drag};
            if (!drag)
                for (auto &b : buttons)
                    if (contains(b.area, p)) {
                        press->action = b.action;
                        break;
                    }
            return true;
        }
    }
    return bool(submit);
}
// Only observe gestures left unclaimed by the viewer's other widgets.
bool RoutePlanner::chartTap(const SDL_Event &event, Point size, bool busy) {
    if (!visible || !panel.valid())
        return false;
    auto input = widgets::pointerEvent(event, size);
    if (!input)
        return false;
    auto p = input->position;
    if ((page == Page::edit || page == Page::point || page == Page::leg || page == Page::issues) && !pending() &&
        !proposal && tap.released(*input, busy)) {
        if (p.y < panel.south)
            at(p);
        return true;
    }
    return false;
}
void RoutePlanner::layout(api::Presentation &renderer, const MeasureTool::Frame &next) {
    auto paint = controls.painter();
    if (frame.size != next.size || frame.view.rotation != next.view.rotation || frame.view.tilt != next.view.tilt)
        cancel();
    frame = next;
    if (visible && geodesics.update(frame.view, frame.size))
        draw(*engine, notice);
    buttons.clear();
    grip = {};
    panel = {};
    if (!visible || !frame.allow || frame.bottom < 112 || frame.size.x < 216) {
        cancel();
        if (!controls.empty())
            renderer.applyUiBatch(controls.clear());
        return;
    }
    auto [base, edge, key, ink] = widgets::panelColors(frame.palette);
    auto accent = frame.palette == ChartPalette::night  ? color(236, 141, 64)
                  : frame.palette == ChartPalette::dusk ? color(132, 203, 204)
                                                        : color(140, 233, 208);
    auto button = [&](Bounds area, Item item) {
        auto text = item.primary ? base : ink;
        auto c = area.center();
        paint.box(area, {edge, item.primary ? accent : key, 1}, 106, 7);
        if (!item.icon.empty()) {
            paint.add(
                OverlayAnnotation{{c.x, area.south + 14}, item.icon, false, 0, OverlayAnnotation::Style::openBridge},
                {item.primary ? base : accent, 0, 1, 22}, 107);
            c.y = area.south + 36;
        }
        paint.text(c, item.title, area.east - area.west - 6, 13, text, 107);
        buttons.push_back({area, std::move(item.action)});
    };
    const double width = std::min(frame.size.x - 8, 792.);
    const double x = std::floor((frame.size.x - width) / 2), bottom = frame.bottom - 4;
    const bool narrow = width < 630;
    auto list = items();
    bool tracking = live && (page == Page::console || page == Page::summary);
    size_t cols = std::min<size_t>(4, size_t((width - 8) / 54));
    if (submit) {
        heading = field;
        detail = entry;
        list.clear();
        auto letter = [this, &list](std::string key, std::string title) {
            list.push_back({std::move(title), "", [this, key] { type(key); }});
        };
        std::string keys = keyboardNumbers ? "1234567890.-"
                           : upper         ? "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                           : "abcdefghijklmnopqrstuvwxyz";
        for (auto c : keys)
            letter({c}, {c});
        if (!keyboardNumbers) {
            letter(" ", "␣");
            list.push_back({"Aa", "", [this] { upper = !upper; }});
        }
        list.push_back({keyboardNumbers ? "ABC" : "123", "", [this] {
                            keyboardNumbers = !keyboardNumbers;
                            offset = 0;
                        }});
        list.push_back({"⌫", "", [this] { fieldKey(FieldKey::erase); }});
        list.push_back({tr("Cancel"), "", [this] { fieldKey(FieldKey::cancel); }});
        list.push_back({tr("Apply"), "", [this] { fieldKey(FieldKey::apply); }});
        cols = std::max<size_t>(4, size_t((width - 8) / 52));
    }
    bool horizontal = !tracking && !submit && !narrow && list.size() <= 4 && !minimized;
    auto maxRows = std::min<size_t>(submit ? 7 : 3, std::max(1, int((bottom - 160) / 52)));
    auto capacity = cols * maxRows;
    bool paging = list.size() > capacity;
    if (!paging || offset >= list.size())
        offset = 0;
    if (paging) {
        auto stride = capacity - 2;
        auto end = std::min(list.size(), offset + stride);
        list = {list.begin() + offset, list.begin() + end};
        list.push_back({"‹", "", [this, stride] { offset = offset > stride ? offset - stride : 0; }});
        list.push_back({"›", "", [this, end] { offset = end; }});
    }
    size_t rows = minimized ? 0 : (list.size() + cols - 1) / cols;
    double topHeight = tracking ? (narrow ? 116 : 86) + (page == Page::summary ? 72 : 0) : 56;
    double height = topHeight + (horizontal ? 0 : rows * 52) + 4;
    panel = {x, bottom - height, x + width, bottom};
    paint.box(panel, {edge, widgets::withAlpha(base, 250), 1}, 104, 9);
    auto y = panel.south + 4;
    double left = x + 5;
    if (tracking) {
        Bounds area{x, y, x + width, y + topHeight - 4};
        console(paint, area, narrow);
        buttons.push_back({area, [this] { go(page == Page::console ? Page::summary : Page::console); }});
        y += topHeight;
    } else {
        auto headingWidth = horizontal ? width * .39 : width - 8;
        if (!submit) {
            button({left, y, left + 48, y + 48}, {page == Page::edit ? "×" : "‹", "", [this] {
                                                      if (task || page == Page::proposal)
                                                          changed();
                                                      else if (page == Page::edit)
                                                          hide(*engine);
                                                      else
                                                          go(Page::edit);
                                                  }});
            left += 54;
            headingWidth -= 54;
        }
        paint.text({left + 4, y + 13}, heading, headingWidth - 12, 16, ink, 107, true);
        paint.text({left + 4, y + 35}, detail, headingWidth - 12, 13, accent, 107, true);
        if (!submit && !horizontal)
            buttons.push_back({{left, y, left + headingWidth, y + 48}, [this] { minimized = !minimized; }});
        if (horizontal)
            left += headingWidth;
        else {
            left = x + 5;
            y += 52;
        }
    }
    if (rows) {
        cols = std::min(cols, list.size());
        double stride = (panel.east - left - 1) / cols;
        for (size_t i = 0; i < list.size(); ++i) {
            double a = left + (i % cols) * stride, b = y + (i / cols) * 52;
            button({a, b, a + stride - 4, b + 48}, std::move(list[i]));
        }
    }
    if (!tracking && !submit && !proposal && !pending()) {
        if (adding)
            for (auto &mark : marks) {
                auto pos = screen(mark.position);
                if (pos.y < 12 || pos.y >= panel.south - 12 || pos.x < 12 || pos.x > frame.size.x - 12)
                    continue;
                paint.add(
                    OverlayAnnotation{pos, "pin-selected-google", false, 0, OverlayAnnotation::Style::openBridge},
                    {base, 0, 1, 24}, 100);
            }
        const auto &points = editor.draft().points;
        for (size_t i = 0; i < points.size(); ++i) {
            auto pos = screen(points[i].position);
            if (pos.y < 12 || pos.y >= panel.south - 12 || pos.x < 12 || pos.x > frame.size.x - 12)
                continue;
            auto fill = points[i].generated ? key : accent;
            if (points[i].generated) {
                paint.add(
                    OverlayScreenPath{
                        {{pos.x, pos.y - 13}, {pos.x + 13, pos.y}, {pos.x, pos.y + 13}, {pos.x - 13, pos.y}}, true},
                    {base, fill, 2}, 101);
            } else
                paint.box(square(pos, 12), {base, fill, 2}, 101, 12);
            paint.text(pos, MeasureTool::pointName(i), 22, 12, points[i].generated ? ink : base, 102);
        }
    }
    if (!submit && (page == Page::point || page == Page::leg || page == Page::details)) {
        auto p = page == Page::leg ? insertion : editor.points()[point];
        if (!press || !press->drag)
            anchor = screen(p);
        auto at = dragPoint ? screen(*dragPoint) : anchor;
        if (dragPoint) {
            auto line = [&](size_t i) {
                for (auto &path : screenLeg(editor.points()[i], *dragPoint))
                    paint.add(std::move(path), {accent, 0, 4}, 100);
            };
            if (page == Page::leg) {
                line(segment);
                line(segment + 1);
            } else {
                if (point)
                    line(point - 1);
                if (point + 1 < editor.points().size())
                    line(point + 1);
            }
        }
        auto dir = route::direction(at, {}, [&](Point center, bool clear) {
            auto box = square(center, hitRadius);
            return box.west >= 0 && box.south >= 0 && box.east <= frame.size.x && box.north < panel.south &&
                   (!clear || std::ranges::none_of(frame.obstacles, [&](Bounds b) { return b.intersects(box); }));
        });
        auto center = route::gripCenter(at, dir);
        grip = square(center, hitRadius);
        paint.add(OverlayScreenPath{{at, center}, false}, {base, 0, 3}, 101);
        paint.box(square(at, 7), {base, accent, 2}, 102, 7);
        paint.box(grip, {base, accent, 2}, 103, hitRadius);
        paint.text(center, page == Page::leg ? "+" : MeasureTool::pointName(point), 40, 16, base, 104);
    }
    if (!renderer.applyUiBatch(controls.replace(std::move(paint))).rejected.empty()) {
        cancel();
        buttons.clear();
        panel = {};
        grip = {};
        renderer.applyUiBatch(controls.clear());
    }
}
} // namespace chart::app
