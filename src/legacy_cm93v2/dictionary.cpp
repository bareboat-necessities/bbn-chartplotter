/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/dictionary.hpp"

#include <algorithm>
#include <charconv>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace chart::cm93 {
namespace {

std::string_view trimmed(std::string_view text) {
    constexpr std::string_view blanks = " \t\r\n";
    const auto first = text.find_first_not_of(blanks);
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

std::optional<std::uint8_t> code(std::string_view text) {
    std::uint8_t value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() ? std::optional(value) : std::nullopt;
}

ValueType valueType(std::string_view text) {
    constexpr std::pair<std::string_view, ValueType> types[]{
        {"aFLOAT", ValueType::real}, {"aBYTE", ValueType::byte}, {"aSTRING", ValueType::text},
        {"aCMPLX", ValueType::prefixedText}, {"aLIST", ValueType::list}, {"aWORD10", ValueType::tenths},
        {"aLONG", ValueType::integer},
    };
    const auto found = std::ranges::find(types, text, &std::pair<std::string_view, ValueType>::first);
    return found == std::end(types) ? ValueType::unknown : found->second;
}

// Calls visit(number, columns) for every "NAME|number|..." line.
template<class Visit>
void readTable(std::string_view text, const Visit& visit) {
    std::vector<std::string_view> columns;
    for (std::size_t position{}; position < text.size();) {
        const auto end = std::min(text.find('\n', position), text.size());
        const auto line = trimmed(text.substr(position, end - position));
        position = end + 1;
        if (line.empty() || line.front() == ';') continue;
        columns.clear();
        for (std::size_t start{}; start <= line.size();) {
            const auto bar = std::min(line.find('|', start), line.size());
            columns.push_back(trimmed(line.substr(start, bar - start)));
            start = bar + 1;
        }
        if (columns.size() < 2 || columns[0].empty()) continue;
        if (const auto number = code(columns[1])) visit(*number, std::span<const std::string_view>(columns));
    }
}

} // namespace

void Dictionary::readClasses(std::string_view text) {
    readTable(text, [&](std::uint8_t number, std::span<const std::string_view> columns) {
        classes[number] = columns[0];
    });
}

void Dictionary::readAttributes(std::string_view text) {
    readTable(text, [&](std::uint8_t number, std::span<const std::string_view> columns) {
        const auto type = columns.size() >= 6 ? columns[5] : columns.size() >= 3 ? columns[2] : std::string_view{};
        attributes[number] = {std::string(columns[0]), valueType(type)};
    });
}

bool Dictionary::complete() const {
    return std::ranges::any_of(classes, [](const auto& name) { return !name.empty(); }) &&
           std::ranges::any_of(attributes, [](const auto& item) { return item.type != ValueType::unknown; });
}

} // namespace chart::cm93
