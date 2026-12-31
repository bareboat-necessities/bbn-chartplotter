/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/widgets/overlay_painter.hpp>
#include <chart_api/chart/widgets/panel_colors.hpp>
#include <chart_api/chart/widgets/pointer.hpp>
#include <chart_api/chart/widgets/shapes.hpp>
#include <chart_api/chart/text_layout.hpp>

#include <SDL.h>

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace chart;
using namespace chart::widgets;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void pagination() {
    const std::string note = "NOAA NOTE\nCafé – 航路\nKeep clear of the submerged wreck.\nEND";
    auto first = textPage(note, 14, 2, 0);
    expect(first.pages >= 3 && first.lines.size() == 2 && first.lines[1] == "Café – 航路",
           "UTF-8 or an explicit text line was damaged");
    const auto last = textPage(note, 14, 2, std::numeric_limits<std::size_t>::max());
    expect(last.page + 1 == last.pages && last.lines.back() == "END", "Last page lost the end of a note");
    const auto wide = textPage("航路航路航路航路", 6, 2, 0);
    expect(wide.lines[0] == "航路航" && wide.lines[1] == "路航路", "Wrapping split a UTF-8 character");
    const auto mixed = textPage("A港湾부산上海", 5, 3, 0);
    expect(mixed.lines == std::vector<std::string>{"A港湾", "부산", "上海"},
           "Wide inspection characters were squeezed into Latin-width columns");
    const auto narrow = textPage("か\u3099港", 1, 2, 0);
    expect(narrow.lines == std::vector<std::string>{"か\u3099", "港"},
           "A combining mark was separated from its kana at a line break");
    const auto empty = textPage({}, 0, 0, 99);
    expect(empty.pages == 1 && empty.page == 0 && empty.lines.empty(), "Empty document paging was invalid");
    const auto huge = textPage(std::string(128 * 1024, 'W'), 20, 8, 100);
    expect(huge.lines.size() == 8 && huge.pages > 800, "Large note was dropped or all pages were allocated");
}

void shortening() {
    const auto shorten = [](std::string text, std::size_t columns) {
        const auto used = shortenText(text, columns);
        return std::pair{text, used};
    };
    expect(shorten("Depth", 5) == std::pair{std::string("Depth"), std::size_t{5}}, "A text that fits was changed");
    expect(shorten("Depths", 5) == std::pair{std::string("Dept…"), std::size_t{5}}, "The ellipsis left the columns");
    expect(shorten("航路航路", 5).first == "航路…", "A wide character was split or squeezed");
    expect(shorten("a\nb", 5).first == "a b", "A line break reached a one-line label");

    expect(clipText("Café", 4) == "Caf" && clipText("Café", 5) == "Café" && clipText("Café", 99) == "Café",
           "Clipping split a UTF-8 character");
    expect(clipText("é", 1).empty() && clipText({}, 3).empty(), "Clipping kept part of a character");
}

void fitting() {
    const std::string name = "Britain south of 57.5 degrees north, Ireland, Channel and northern France";
    const auto joined = [](const FittedText& text) {
        std::string whole;
        for (const auto& line : text.lines) whole += (whole.empty() ? "" : " ") + line;
        return whole;
    };
    expect(textWidth({}, 16) == 0 && textWidth("Chart", 32) > 1.8 * textWidth("Chart", 16) &&
           textWidth("Chart", 16, true) > textWidth("Chart", 16), "Text is not measured in its font");
    expect(fitText("Europe", 200, 20, 16, 13).lines == std::vector<std::string>{"Europe"}, "A short label was wrapped");

    // Room for it: wrap and keep the size.
    const auto wrapped = fitText(name, 300, 80, 16, 13);
    expect(wrapped.size == 16 && wrapped.lines.size() > 1 && joined(wrapped) == name, "A long label shrank or lost text");
    // Less room: smaller letters, but never below the limit.
    const auto smaller = fitText(name, 260, 50, 16, 13);
    expect(smaller.size < 16 && smaller.size >= 13 && joined(smaller) == name, "A label was cut before it had to be");
    const auto cut = fitText(name, 160, 40, 16, 13);
    expect(cut.size >= 13 && cut.lines.back().ends_with("…"), "A label that is too long does not say so");
    for (const auto* text : {&wrapped, &smaller, &cut}) {
        const double width = text == &wrapped ? 300 : text == &smaller ? 260 : 160;
        for (const auto& line : text->lines)
            expect(textWidth(line, text->size) <= width + 1, "A line of a label is too wide");
    }
    expect(fitText(name, 160, 5, 16, 13).lines.size() == 1, "A flat label has no line");
    // Languages without spaces wrap too, and a long word is not lost.
    expect(fitText("日本および周辺海域の海図", 80, 200, 16, 13).lines.size() > 1, "Japanese text was not wrapped");
    const auto word = fitText("Donaudampfschifffahrtsgesellschaft", 120, 60, 16, 13);
    std::string letters;
    for (const auto& line : word.lines) letters += line;
    expect(letters == "Donaudampfschifffahrtsgesellschaft", "A long word lost its letters");
    expect(fitText("One\nTwo", 200, 60, 16, 13).lines == std::vector<std::string>{"One", "Two"}, "Lost a line break");
}

void shapes() {
    const Bounds left{0, 0, 10, 10}, right{10, 0, 20, 10};
    expect(contains(left, {0, 0}) && !contains(left, {10, 5}) && contains(right, {10, 5}) && !contains(left, {5, 10}),
           "Neighbouring boxes share a point");
    const auto box = rectangle({1, 2, 3, 4}, 5, 6);
    expect(box.closed && box.points == std::vector<Point>{{1, 2}, {3, 2}, {3, 4}, {1, 4}} &&
           box.cornerRadius == 5 && box.cornerMark == 6, "Wrong rectangle");
    const auto ring = circle({5, 5}, 2, 4);
    const auto near = [](Point a, Point b) { return std::hypot(a.x - b.x, a.y - b.y) < 1e-9; };
    expect(ring.size() == 4 && near(ring[0], {5, 3}) && near(ring[1], {7, 5}) && near(ring[2], {5, 7}),
           "A circle does not run clockwise from the top");
    expect(withAlpha(color(1, 2, 3), 4) == color(1, 2, 3, 4), "Wrong channel for the alpha");
}

void painting() {
    OverlayBlock block(100);
    expect(block.empty() && !block.missing(std::vector<OverlayId>{100}), "An empty widget owns an overlay");
    auto paint = block.painter();
    paint.box({0, 0, 4, 4}, {1, 2, 3}, 7, 2);
    paint.text({2, 2}, "OK", 30, 14, color(9, 9, 9), 8);
    paint.add(OverlayScreenPath{{{0, 0}, {4, 4}}, false}, {1, 0, 2}, 9);
    expect(paint.size() == 3, "The painter lost an element");
    auto batch = block.replace(std::move(paint));
    expect(batch.upsert.size() == 3 && batch.remove.empty(), "The first drawing is incomplete");
    for (std::size_t i = 0; i < batch.upsert.size(); ++i) {
        const auto& element = batch.upsert[i];
        expect(element.id == 100 + i && element.policy.zOrder == 7 + int(i) && !element.policy.pickable,
               "Wrong id or layer of an element");
    }
    const auto* label = std::get_if<OverlayAnnotation>(&batch.upsert[1].geometry);
    expect(label && label->text == "OK" && !label->leftAligned && label->maxWidthPixels == 30 &&
           batch.upsert[1].style == OverlayStyle{color(9, 9, 9), 0, 1, 14}, "Wrong label");
    expect(block.missing(std::vector<OverlayId>{7, 102}) && !block.missing(std::vector<OverlayId>{99, 103}) &&
           !block.missing({}), "Wrong owner of an unavailable overlay");

    paint = block.painter();
    paint.box({0, 0, 4, 4}, {}, 7);
    batch = block.replace(std::move(paint));
    expect(batch.upsert.size() == 1 && batch.remove == std::vector<OverlayId>{101, 102}, "Left a stale overlay on screen");
    batch = block.clear();
    expect(batch.upsert.empty() && batch.remove == std::vector<OverlayId>{100} && block.empty(), "Clearing left an overlay");
    expect(block.clear().remove.empty(), "Removed an overlay twice");
}

void pointers() {
    using Phase = PointerEvent::Phase;
    const Point window{400, 200};
    SDL_Event event{};
    event.type = SDL_FINGERDOWN;
    event.tfinger.touchId = 3;
    event.tfinger.fingerId = 4;
    event.tfinger.x = .25F;
    event.tfinger.y = .5F;
    auto input = pointerEvent(event, window);
    expect(input && input->phase == Phase::down && input->position == Point{100, 100} && input->primary() &&
           input->finger == Finger{3, 4}, "Wrong finger press");
    event.type = SDL_FINGERUP;
    expect(pointerEvent(event, window)->phase == Phase::up, "Wrong finger release");
    event.tfinger.x = std::numeric_limits<float>::quiet_NaN();
    expect(isPointerEvent(event) && !pointerEvent(event, window), "Accepted a finger without a position");
    event.tfinger.x = 0;
    event.tfinger.touchId = SDL_MOUSE_TOUCHID;
    expect(!pointerEvent(event, window), "The mouse also acted as a finger");

    event = {};
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = 12;
    event.button.y = 34;
    input = pointerEvent(event, window);
    expect(input && input->phase == Phase::down && input->position == Point{12, 34} && input->primary() && !input->finger,
           "Wrong mouse press");
    event.button.button = SDL_BUTTON_RIGHT;
    expect(!pointerEvent(event, window)->primary(), "The right button acted as the left one");
    event.button.which = SDL_TOUCH_MOUSEID;
    expect(!pointerEvent(event, window), "A finger also acted as the mouse");

    event = {};
    event.type = SDL_MOUSEMOTION;
    event.motion.state = SDL_BUTTON_LMASK;
    input = pointerEvent(event, window);
    expect(input && input->phase == Phase::move && input->held == SDL_BUTTON_LMASK && !input->primary(), "Wrong mouse move");

    event = {};
    event.type = SDL_MOUSEWHEEL;
#if SDL_VERSION_ATLEAST(2, 26, 0)
    event.wheel.mouseX = 5;
    event.wheel.mouseY = 6;
    expect(wheelPosition(event.wheel) == Point{5, 6}, "Wrong wheel position");
#endif
    input = pointerEvent(event, window);
    expect(input && input->phase == Phase::wheel && !input->primary(), "Wrong wheel step");

    event = {};
    event.type = SDL_KEYDOWN;
    expect(!isPointerEvent(event) && !pointerEvent(event, window), "A key acted as a pointer");
}

} // namespace

int main() {
    try {
        pagination();
        shortening();
        fitting();
        shapes();
        painting();
        pointers();
        std::cout << "Widget tests passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
