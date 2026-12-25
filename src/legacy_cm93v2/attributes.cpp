/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/attributes.hpp"

#include "serde/binary.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <string>

namespace chart::cm93 {
namespace {

// The shortest decimal number that reads back as the same float. It turns
// 3.29999995 into the 3.3 that was meant.
double decimal(float value) {
    std::array<char, 32> text{};
    const auto [end, error] = std::to_chars(text.data(), text.data() + text.size(), value);
    double result{value};
    if (error == std::errc{}) std::from_chars(text.data(), end, result);
    return result;
}

std::string_view terminated(serde::Reader& input) {
    const auto rest = input.remaining();
    const auto end = std::ranges::find(rest, std::uint8_t{});
    if (end == rest.end()) serde::invalid();
    const auto bytes = input.take(static_cast<std::uint64_t>(end - rest.begin()) + 1);
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size() - 1};
}

AttributeValue readValue(ValueType type, serde::Reader& input) {
    switch (type) {
    case ValueType::byte: return std::int64_t{input.byte()};
    case ValueType::word: return std::int64_t{input.fixed<std::uint16_t>()};
    case ValueType::integer: return std::int64_t{std::bit_cast<std::int32_t>(input.fixed<std::uint32_t>())};
    case ValueType::tenths: return input.fixed<std::uint16_t>() / 10.0;
    case ValueType::real: {
        const auto value = input.fixed<float>();
        return std::isfinite(value) ? AttributeValue(decimal(value)) : AttributeValue{};
    }
    case ValueType::text: return utf8(terminated(input));
    case ValueType::prefixedText:
        input.take(3); // A header of unknown meaning.
        return utf8(terminated(input));
    case ValueType::list: {
        std::string codes;
        for (const auto code : input.take(input.byte())) {
            if (!codes.empty()) codes += ',';
            codes += std::to_string(code);
        }
        return codes;
    }
    case ValueType::unknown: break;
    }
    serde::invalid();
}

bool validUtf8(std::string_view text) {
    for (std::size_t i = 0; i < text.size();) {
        const auto lead = static_cast<unsigned char>(text[i]);
        const std::size_t length = lead < 0x80 ? 1 : lead >= 0xc2 && lead < 0xe0 ? 2 :
            lead >= 0xe0 && lead < 0xf0 ? 3 : lead >= 0xf0 && lead < 0xf5 ? 4 : 0;
        if (!length || length > text.size() - i) return false;
        for (std::size_t next = 1; next < length; ++next) {
            if ((static_cast<unsigned char>(text[i + next]) & 0xc0U) != 0x80) return false;
        }
        // Not a longer form than needed, a surrogate or beyond U+10FFFF.
        const auto second = length > 1 ? static_cast<unsigned char>(text[i + 1]) : 0;
        if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
            (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) return false;
        i += length;
    }
    return true;
}

void append(std::string& output, char16_t character) {
    const unsigned value = character;
    if (value < 0x80) {
        output += static_cast<char>(value);
    } else if (value < 0x800) {
        output += static_cast<char>(0xc0U | value >> 6U);
        output += static_cast<char>(0x80U | (value & 0x3fU));
    } else {
        output += static_cast<char>(0xe0U | value >> 12U);
        output += static_cast<char>(0x80U | (value >> 6U & 0x3fU));
        output += static_cast<char>(0x80U | (value & 0x3fU));
    }
}

} // namespace

bool readAttributes(const CellObject& object, const Dictionary& dictionary,
                    const std::function<void(std::uint8_t, AttributeValue)>& visit) {
    serde::Reader input(object.attributes);
    for (unsigned left = object.attributeCount; left != 0; --left) {
        try {
            const auto number = input.byte();
            auto value = readValue(dictionary.attributes[number].type, input);
            visit(number, std::move(value));
        } catch (const std::runtime_error&) {
            return false;
        }
    }
    return true;
}

std::string utf8(std::string_view text) {
    while (!text.empty() && static_cast<unsigned char>(text.back()) <= ' ') text.remove_suffix(1);
    if (validUtf8(text)) return std::string(text);
    // Windows-1252 differs from Latin-1 in this block only.
    constexpr std::array<char16_t, 32> punctuation{
        0x20ac, 0xfffd, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0xfffd, 0x017d, 0xfffd,
        0xfffd, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0xfffd, 0x017e, 0x0178,
    };
    std::string result;
    result.reserve(text.size() * 2);
    for (const auto c : text) {
        const auto byte = static_cast<unsigned char>(c);
        append(result, byte >= 0x80 && byte < 0xa0 ? punctuation[byte - 0x80U] : char16_t{byte});
    }
    return result;
}

} // namespace chart::cm93
