/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <chart_api/chart/widgets/shapes.hpp>

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// On-screen keys for text and numbers. The host draws them in its own colors.
namespace chart::widgets {

struct PadKey {
    enum class Action { text, erase, shift, symbols, sign, apply };
    Action action{};
    std::string text;
    Bounds area;
};

// The line being edited.
struct TextField {
    enum class Shift { off, once, lock };
    std::string text;
    bool selected{}; // The next key replaces everything, as in a dialog on a computer.
    bool changed{};
    bool symbols{};
    Shift shift{};

    // Names start with a capital letter.
    void open(std::string initial, bool name = false) {
        *this = {};
        text = std::move(initial);
        selected = !text.empty();
        shift = name ? Shift::once : Shift::off;
    }
    void insert(std::string_view more) {
        if (std::exchange(selected, false)) text.clear();
        if (text.size() + more.size() <= 256) text += more;
        if (shift == Shift::once) shift = Shift::off;
        changed = true;
    }
    void erase() {
        changed = true;
        if (std::exchange(selected, false)) text.clear();
        if (text.empty()) return;
        auto n = text.size() - 1;
        while (n && (text[n] & 0xc0) == 0x80) --n; // The whole UTF-8 character.
        text.resize(n);
    }
    void negate() {
        changed = true;
        selected = false;
        if (text.starts_with('-')) text.erase(0, 1);
        else text.insert(0, 1, '-');
    }
    // Everything but apply, which belongs to the host.
    void press(const PadKey& key) {
        using Action = PadKey::Action;
        if (key.action == Action::text) insert(key.text);
        else if (key.action == Action::erase) erase();
        else if (key.action == Action::sign) negate();
        else if (key.action == Action::symbols) symbols = !symbols;
        else if (key.action == Action::shift) shift = shift == Shift::lock ? Shift::off : Shift(int(shift) + 1);
    }
};

// Rows of a typewriter, with the digits on top where there is room for them.
inline std::vector<PadKey> letterPad(const Bounds& area, const TextField& field, double gap = 4) {
    const auto unit = (area.east - area.west + gap) / 10;
    const bool digits = area.north - area.south >= 5 * 40;
    const int rows = digits ? 5 : 4;
    const auto stride = (area.north - area.south + gap) / rows;
    std::vector<PadKey> keys;
    double x = 0, y = area.south;
    const auto add = [&](PadKey::Action action, std::string text, double width) {
        keys.push_back({action, std::move(text),
                        {area.west + x * unit, y, area.west + (x + width) * unit - gap, y + stride - gap}});
        x += width;
    };
    const auto letters = [&](std::string_view row) {
        for (auto c : row) {
            if (field.shift != TextField::Shift::off && c >= 'a' && c <= 'z') c = char(c - 'a' + 'A');
            add(PadKey::Action::text, {c}, 1);
        }
    };
    const auto next = [&](double indent) {
        x = indent;
        y += stride;
    };
    if (digits) {
        letters("1234567890");
        next(0);
    }
    if (field.symbols) {
        letters(digits ? "!?&@#%*+=~" : "1234567890");
        next(0);
        letters("-/:;()'\"\\|");
        next(1.5);
        letters("_[]{}<>");
    } else {
        letters("qwertyuiop");
        next(.5);
        letters("asdfghjkl");
        next(0);
        add(PadKey::Action::shift, {}, 1.5);
        letters("zxcvbnm");
    }
    add(PadKey::Action::erase, {}, 1.5);
    next(0);
    add(PadKey::Action::symbols, field.symbols ? "abc" : digits ? "-/:" : "123", 1.5);
    letters("-");
    add(PadKey::Action::text, " ", 4);
    letters(".");
    add(PadKey::Action::apply, {}, 2.5);
    return keys;
}

// The order of a telephone, with tall keys to erase and to finish.
inline std::vector<PadKey> numberPad(const Bounds& area, bool sign, double gap = 4) {
    const auto width = (area.east - area.west + gap) / 4, height = (area.north - area.south + gap) / 4;
    std::vector<PadKey> keys;
    const auto add = [&](PadKey::Action action, std::string text, int column, int row, int across = 1, int down = 1) {
        const auto x = area.west + column * width, y = area.south + row * height;
        keys.push_back({action, std::move(text), {x, y, x + across * width - gap, y + down * height - gap}});
    };
    using Action = PadKey::Action;
    for (int i = 0; i < 9; ++i) add(Action::text, std::string(1, char('1' + i)), i % 3, i / 3);
    add(Action::text, "0", 0, 3, 2);
    add(Action::text, ".", 2, 3);
    add(Action::erase, {}, 3, 0, 1, sign ? 1 : 2);
    if (sign) add(Action::sign, {}, 3, 1);
    add(Action::apply, {}, 3, 2, 1, 2);
    return keys;
}

// The symbol of a key without a letter.
inline const char* keySymbol(const PadKey& key, const TextField& field) {
    switch (key.action) {
    case PadKey::Action::erase: return "backspace-google";
    case PadKey::Action::shift: return field.shift == TextField::Shift::lock ? "shift-lock" : "shift";
    case PadKey::Action::sign: return "plus-minus";
    case PadKey::Action::apply: return "check-google";
    default: return "";
    }
}

} // namespace chart::widgets
