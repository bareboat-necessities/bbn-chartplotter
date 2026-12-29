#include "../../ui_widgets/panel_colors.hpp"
#include "planner.hpp"
#include <algorithm>
#include <chart_api/chart/text_layout.hpp>

namespace chart::app {
using ui::tr;
using widgets::contains;
namespace {
constexpr double hitRadius = route::gripSize / 2;
constexpr double finishRadius = 18; // Tapping the last point again ends the route.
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
        const auto &placed = editor.points();
        if (!placed.empty() && separation(p, screen(placed.back())) <= finishRadius) {
            point = placed.size() - 1;
            if (placed.size() > 1)
                place(false);
            else
                go(Page::point);
            return;
        }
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
bool RoutePlanner::handle(api::Engine &, const SDL_Event &event, Point size, bool busy) {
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
            entry.insert(event.text.text);
            return true;
        }
        if (event.type == SDL_KEYDOWN) {
            switch (event.key.keysym.sym) {
            case SDLK_ESCAPE:
                fieldKey(FieldKey::cancel);
                break;
            case SDLK_RETURN:
            case SDLK_KP_ENTER:
                fieldKey(FieldKey::apply);
                break;
            case SDLK_BACKSPACE:
                fieldKey(FieldKey::erase);
                break;
            case SDLK_RIGHT:
            case SDLK_END:
                entry.selected = false;
                break;
            default:
                break;
            }
            return true;
        }
    } else if (event.type == SDL_KEYDOWN) {
        const bool placed = page == Page::edit && adding && editor.points().size() > 1;
        const auto pressed = event.key.keysym.sym;
        if (placed && (pressed == SDLK_ESCAPE || pressed == SDLK_RETURN || pressed == SDLK_KP_ENTER)) {
            place(false);
            return true;
        }
        if (pressed == SDLK_ESCAPE) {
            back();
            return true;
        }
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
        press->moved |= separation(p, origin) > (input->finger ? 12 : 5);
        if (press->drag && press->moved)
            dragPoint = position({anchor.x + p.x - origin.x, anchor.y + p.y - origin.y});
        if (step == Step::up) {
            auto capture = std::exchange(press, {});
            auto target = std::exchange(dragPoint, {});
            if (capture->drag && capture->moved && target) {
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
        // The point itself moves too, not only the handle beside it.
        const bool marker = grip.valid() && page != Page::leg && !contains(panel, p) && separation(p, anchor) <= hitRadius;
        const bool drag = grip.valid() && (marker || contains(grip, p));
        if (drag || contains(panel, p)) {
            tap.cancel();
            press = Capture{widgets::PointerOwner(*input), p, {}, drag};
            if (marker && !contains(grip, p))
                press->action = [this, p] { at(p); };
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
// The entry on the left and the keys on the right, or below it on a narrow screen.
void RoutePlanner::editField(widgets::OverlayPainter &paint, const Draw &button, std::uint32_t accent) {
    using enum Item::Look;
    const auto [base, edge, control, ink] = widgets::panelColors(frame.palette);
    const bool words = keys == Keys::name || keys == Keys::text;
    const bool steps = keys == Keys::measure || keys == Keys::speed;
    const bool beside = !words && frame.size.x >= 560;
    const double bottom = frame.bottom - 4, room = bottom - 8;
    const double width = std::min(frame.size.x - 8, words ? 720. : beside ? 580. : 420.);
    const double x = std::floor((frame.size.x - width) / 2);
    constexpr double top = 56;
    const double rows = beside ? 4 : words ? (room - top >= 5 * 46 ? 5 : 4) : steps ? 5 : 4;
    const double stride = std::clamp((room - (beside ? 0 : top)) / rows, 34., 52.);
    panel = {x, bottom - rows * stride - (beside ? 0 : top) - 5, x + width, bottom};
    paint.box(panel, {edge, widgets::withAlpha(base, 250), 1}, 104, 9);

    const double y = panel.south + 5, left = x + 5, right = x + width - 5;
    const double split = beside ? left + (width - 10) * .42 : right;
    button({left, y, left + 48, y + 48}, {"", "chevron-left-google", [this] { fieldKey(FieldKey::cancel); }});
    // Tapping the value switches between replacing it and adding to it.
    const Bounds box = beside ? Bounds{left, y + stride, split - 6, y + 2 * stride - 4} : Bounds{left + 52, y, right, y + 48};
    paint.box(box, {accent, entry.selected ? accent : control, 1.5}, 106, 7);
    buttons.push_back({box, [this] { entry.selected = !entry.selected && !entry.text.empty(); }});
    const auto tint = entry.selected ? base : ink;
    const auto unit = keys == Keys::speed ? " kn" : keys == Keys::measure ? feet ? " ft" : " m" : "";
    auto text = entry.text + (entry.selected ? "" : "│");
    if (entry.text.empty() && !placeholder.empty())
        text = "│ ≈ " + placeholder;
    const double line = beside ? box.center().y : y + 32;
    paint.text({box.west + 10, line}, text + unit, box.east - box.west - 20, beside ? 24 : 19, tint, 107, true);
    if (beside)
        paint.text({left + 58, y + 24}, field, split - left - 66, 16, ink, 107, true);
    else
        paint.text({box.west + 10, y + 12}, field, box.east - box.west - 20, 12, entry.selected ? base : accent, 107, true);

    auto row = [&](int index, std::vector<Item> list) {
        const double south = beside ? y + index * stride : y + top - 4;
        const double each = (split - (beside ? 2 : -4) - left) / double(list.size());
        for (std::size_t i = 0; i < list.size(); ++i)
            button({left + i * each, south, left + (i + 1) * each - 4, south + stride - 4}, std::move(list[i]));
    };
    if (steps) {
        std::vector<Item> change{{"−", "", [this] { step(-1); }}, {"+", "", [this] { step(1); }}};
        std::vector<Item> units;
        if (keys == Keys::measure)
            units = {{"m", "", [this] { useUnit(false); }, feet ? normal : chosen},
                     {"ft", "", [this] { useUnit(true); }, feet ? chosen : normal}};
        if (beside) {
            row(2, std::move(change));
            if (!units.empty())
                row(3, std::move(units));
        } else {
            std::ranges::move(units, std::back_inserter(change));
            row(0, std::move(change));
        }
    }
    const Bounds pad{beside ? split : left, beside ? y : y + top - 4 + (steps ? stride : 0), right, bottom - 5};
    for (auto &key : words ? widgets::letterPad(pad, entry) : widgets::numberPad(pad, keys == Keys::number)) {
        using Action = widgets::PadKey::Action;
        const bool lit = key.action == Action::shift && entry.shift != widgets::TextField::Shift::off;
        const auto look = key.action == Action::apply ? primary : lit ? chosen : normal;
        const auto area = key.area;
        button(area, {key.text == " " ? "␣" : key.text, widgets::keySymbol(key, entry), [this, key] {
                          if (key.action == Action::apply)
                              fieldKey(FieldKey::apply);
                          else
                              entry.press(key);
                      }, look});
    }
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
    using enum Item::Look;
    auto button = [&](Bounds area, Item item) {
        const bool main = item.look == primary, off = item.look == disabled, lit = item.look == chosen;
        const auto text = main ? base : off ? edge : ink, tint = main ? base : off ? edge : accent;
        const double room = area.east - area.west - 8;
        auto c = area.center();
        const bool pressed = press && !press->moved && !off && contains(area, press->start);
        paint.box(area, {lit ? accent : edge, pressed ? edge : main ? accent : off ? base : key, lit ? 2. : 1.}, 106, 7);
        auto symbol = [&](Point at, double side) {
            paint.add(OverlayAnnotation{at, item.icon, false, 0, OverlayAnnotation::Style::openBridge},
                      {tint, 0, 1, side}, 107);
        };
        if (!item.icon.empty() && item.title.empty())
            symbol(c, 26);
        else if (!item.icon.empty()) {
            if (item.value.empty())
                symbol({c.x, area.south + 14}, 22);
            else {
                symbol({area.west + 16, area.south + 14}, 20);
                paint.text({(area.west + 28 + area.east) / 2, area.south + 14}, item.value, room - 24, 13, tint, 107);
            }
            paint.text({c.x, area.south + 36}, item.title, room, 13, text, 107);
        } else if (!item.value.empty()) {
            paint.text({c.x, area.south + 13}, item.title, room, 12, tint, 107);
            paint.text({c.x, area.south + 33}, item.value, room, 16, text, 107);
        } else
            paint.text(c, item.title, room, submit ? 20 : 13, text, 107);
        buttons.push_back({area, off ? std::function<void()>{} : std::move(item.action)});
    };
    auto show = [&] {
        if (renderer.applyUiBatch(controls.replace(std::move(paint))).rejected.empty())
            return;
        cancel();
        buttons.clear();
        panel = {};
        grip = {};
        renderer.applyUiBatch(controls.clear());
    };
    if (submit) {
        editField(paint, button, accent);
        show();
        return;
    }
    const double width = std::min(frame.size.x - 8, 792.);
    const double x = std::floor((frame.size.x - width) / 2), bottom = frame.bottom - 4;
    const bool narrow = width < 630;
    auto list = items();
    const bool tracking = live && (page == Page::console || page == Page::summary);
    size_t cols = std::min<size_t>(narrow ? 4 : 6, size_t((width - 8) / 54));
    if (page == Page::home && narrow)
        cols = 2;
    // A charted note takes as many rows as it needs.
    const bool reading = (page == Page::cautions || (page == Page::issues && !detail.empty())) && !task;
    const bool horizontal = !tracking && !narrow && !reading && list.size() * 90 < width * .61 && !minimized;
    std::optional<Item> corner;
    if (!horizontal)
        if (auto item = std::ranges::find_if(list, &Item::header); item != list.end()) {
            corner = std::move(*item);
            list.erase(item);
        }
    const auto maxRows = std::min<size_t>(3, std::max(1, int((bottom - 160) / 52)));
    auto capacity = cols * maxRows;
    bool paging = list.size() > capacity;
    if (!paging || offset >= list.size())
        offset = 0;
    if (paging) {
        auto stride = capacity - 2;
        auto end = std::min(list.size(), offset + stride);
        const bool more = end < list.size();
        list = {list.begin() + offset, list.begin() + end};
        list.push_back({"", "chevron-left-google", [this, stride] { offset = offset > stride ? offset - stride : 0; },
                        offset ? normal : disabled});
        list.push_back({"", "chevron-right-google", [this, end] { offset = end; }, more ? normal : disabled});
    }
    size_t rows = minimized ? 0 : (list.size() + cols - 1) / cols;
    // Rows of the same length.
    if (rows && !paging)
        cols = (list.size() + rows - 1) / rows;
    double topHeight = tracking ? (narrow ? 116 : 86) + (page == Page::summary ? 72 : 0) : 56;
    widgets::FittedText note;
    if (reading) {
        const double room = std::max(18., bottom - rows * 52 - 120);
        note = widgets::fitText(detail, width - 74, room, 13, 11);
        nextNoteLine = 0;
        const auto fitting = note.lines.size();
        if (auto whole = widgets::fitText(detail, width - 74, 1e6, note.size, note.size);
            whole.lines.size() > fitting) {
            // Next turns the page first.
            const auto first = noteLine < whole.lines.size() ? noteLine : 0, last = std::min(first + fitting, whole.lines.size());
            note.lines = {whole.lines.begin() + first, whole.lines.begin() + last};
            if (last < whole.lines.size())
                nextNoteLine = last;
            if (page == Page::issues && nextNoteLine && !list.empty() && !offset) {
                list.front().title = tr("Next");
                list.front().look = primary;
            } else if (page == Page::cautions && !list.empty() && (first || nextNoteLine))
                list.back().look = primary;
        }
        topHeight += (fitting - 1) * note.size * widgets::textPitch;
    }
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
        const bool first = page == Page::home || page == Page::edit;
        button({left, y, left + 48, y + 48}, {"", first ? "close-google" : "chevron-left-google", [this, first] {
                                                  if (first && !task)
                                                      hide(*engine);
                                                  else
                                                      back();
                                              }});
        left += 54;
        headingWidth -= 54;
        if (corner) {
            headingWidth -= 52;
            corner->title.clear();
            button({left + headingWidth, y, left + headingWidth + 48, y + 48}, std::move(*corner));
        }
        paint.text({left + 4, y + 13}, heading, headingWidth - 12, 16, ink, 107, true);
        if (reading)
            for (size_t i = 0; i < note.lines.size(); ++i)
                paint.text({left + 4, y + 35 + i * note.size * widgets::textPitch}, note.lines[i], headingWidth - 12,
                           note.size, accent, 107, true);
        else
            paint.text({left + 4, y + 35}, detail, headingWidth - 12, 13, accent, 107, true);
        if (!horizontal)
            buttons.push_back({{left, y, left + headingWidth, y + 48}, [this] { minimized = !minimized; }});
        if (horizontal)
            left += headingWidth;
        else {
            left = x + 5;
            y += topHeight - 4;
        }
    }
    if (rows) {
        cols = std::min(cols, list.size());
        double stride = (panel.east - left - 1) / cols;
        for (size_t i = 0; i < list.size(); ++i) {
            double a = left + (i % cols) * stride, b = y + (i / cols) * 52;
            // The main action takes the rest of the last row.
            const bool wide = i + 1 == list.size() && list[i].look == primary;
            button({a, b, wide ? panel.east - 5 : a + stride - 4, b + 48}, std::move(list[i]));
        }
    }
    if (!tracking && !proposal && !pending()) {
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
    if (page == Page::point || page == Page::leg || page == Page::details) {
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
    show();
}
} // namespace chart::app
