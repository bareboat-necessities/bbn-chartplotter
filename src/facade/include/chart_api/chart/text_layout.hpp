/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// Columns are display columns: a CJK character takes two and a combining mark none.
// UTF-8 sequences are never split.
namespace chart::widgets {

// Unicode case folding for localized search.
[[nodiscard]] std::string foldCase(std::string_view text);

struct TextPage {
    std::vector<std::string> lines;
    std::size_t page{};
    std::size_t pages{1};
};

// Wraps at spaces and explicit line breaks. Only one page is allocated.
[[nodiscard]] TextPage textPage(std::string_view text, std::size_t columns, std::size_t rows, std::size_t page);

// Ends a longer text with an ellipsis and returns the columns that it takes.
std::size_t shortenText(std::string& text, std::size_t columns);

// Width of one line in logical pixels, in the font of the screen annotations.
[[nodiscard]] double textWidth(std::string_view text, double size, bool bold = false);

struct FittedText {
    std::vector<std::string> lines;
    double size{};
};

// Distance between the rows of a label, in text sizes.
inline constexpr double textPitch = 1.22;

// Breaks a label into the rows that this height holds, at least one. A label that is
// still too long is drawn smaller, but never below the smallest size. Past that it
// ends with an ellipsis.
[[nodiscard]] FittedText fitText(std::string_view text, double width, double height, double size, double smallest,
                                 bool bold = false);

// The longest valid start of the text within a number of bytes.
[[nodiscard]] std::string_view clipText(std::string_view text, std::size_t bytes);

} // namespace chart::widgets
