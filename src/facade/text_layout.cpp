/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include <chart_api/chart/text_layout.hpp>
#include <chart_api/chart/drawing.hpp>

#include <algorithm>
#include <glib.h>
#include <memory>

namespace chart {
// Width of one UTF-8 code point for fixed-column inspection panels.
unsigned screenCharacterColumns(std::string_view character) {
    if (character.empty()) return 0;
    if (static_cast<unsigned char>(character.front()) < 0x80) return 1;
    const auto value = g_utf8_get_char_validated(character.data(), character.size());
    if (!g_unichar_validate(value)) return 1;
    if (g_unichar_iszerowidth(value)) return 0;
    return g_unichar_iswide(value) ? 2 : 1;
}
} // namespace chart

namespace chart::widgets {
std::string foldCase(std::string_view text) {
    if (text.empty() || !g_utf8_validate(text.data(), text.size(), nullptr))
        return std::string(text);
    std::unique_ptr<gchar, decltype(&g_free)> folded(g_utf8_casefold(text.data(), text.size()), g_free);
    return folded.get();
}

namespace {

bool continuation(char c) { return (static_cast<unsigned char>(c) & 0xc0) == 0x80; }

std::size_t nextCharacter(std::string_view text, std::size_t position) {
    ++position;
    while (position < text.size() && continuation(text[position])) ++position;
    return position;
}

struct TextLine { std::size_t end; std::size_t next; };
TextLine lineEnd(std::string_view text, std::size_t start, std::size_t columns) {
    auto position = start;
    std::size_t lastSpace = std::string_view::npos;
    std::size_t column = 0;
    while (position < text.size()) {
        if (text[position] == '\n') return {position, position + 1};
        const auto next = nextCharacter(text, position);
        const auto width = screenCharacterColumns(text.substr(position, next - position));
        // Always consume the first character, even in a one-column panel.
        // A combining mark can still join the last character of a full row.
        if (width && position != start && column + width > columns) break;
        if (text[position] == ' ') lastSpace = position;
        column += width;
        position = next;
    }
    if (position < text.size() && lastSpace != std::string_view::npos && lastSpace > start) {
        return {lastSpace, lastSpace + 1};
    }
    return {position, position};
}

} // namespace

TextPage textPage(std::string_view text, std::size_t columns, std::size_t rows, std::size_t requestedPage) {
    columns = std::clamp<std::size_t>(columns, 1, 200);
    rows = std::clamp<std::size_t>(rows, 1, 200);
    std::size_t count = 0;
    for (std::size_t cursor = 0; cursor < text.size(); ++count) cursor = lineEnd(text, cursor, columns).next;
    TextPage result;
    result.pages = std::max<std::size_t>(1, (count + rows - 1) / rows);
    result.page = std::min(requestedPage, result.pages - 1);
    const auto first = result.page * rows;
    std::size_t line = 0;
    for (std::size_t cursor = 0; cursor < text.size() && line < first + rows; ++line) {
        const auto end = lineEnd(text, cursor, columns);
        if (line >= first) {
            auto& value = result.lines.emplace_back(text.substr(cursor, end.end - cursor));
            for (auto& c : value) if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = ' ';
        }
        cursor = end.next;
    }
    return result;
}

std::size_t shortenText(std::string& text, std::size_t columns) {
    std::size_t used{}, last{};
    for (std::size_t i = 0; i < text.size();) {
        if (static_cast<unsigned char>(text[i]) < 32) text[i] = ' ';
        const auto start = i;
        i = nextCharacter(text, start);
        const auto width = screenCharacterColumns(std::string_view(text).substr(start, i - start));
        if (used + width > columns) {
            text.resize(last);
            text += "…";
            return columns;
        }
        used += width;
        if (used < columns) last = i;
    }
    return used;
}

std::string_view clipText(std::string_view text, std::size_t bytes) {
    auto count = std::min(bytes, text.size());
    while (count && count < text.size() && continuation(text[count])) --count;
    return text.substr(0, count);
}

} // namespace chart::widgets
