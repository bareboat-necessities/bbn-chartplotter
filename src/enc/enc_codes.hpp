/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <ogr_feature.h>

#include <charconv>
#include <string_view>
#include <utility>

namespace chart::enc_codes {

inline std::string_view trim(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto start = text.find_first_not_of(whitespace);
    if (start == std::string_view::npos) {
        return {};
    }
    return text.substr(start, text.find_last_not_of(whitespace) - start + 1);
}

inline int fieldIndex(const OGRFeature& feature, const char* field) {
    const int index = feature.GetFieldIndex(field);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? index : -1;
}

template <class Visit>
void textCodes(std::string_view values, Visit visit) {
    values = trim(values);
    // OGR's flattened string representation can contain a counted list.
    if (values.starts_with('(') && values.ends_with(')')) {
        const auto colon = values.find(':');
        if (colon != std::string_view::npos) {
            values = values.substr(colon + 1, values.size() - colon - 2);
        }
    }
    while (!values.empty()) {
        const auto separator = values.find_first_of(",/");
        const auto value = trim(values.substr(0, separator));
        if (!value.empty()) {
            int code{};
            const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), code);
            if (error == std::errc{} && end == value.data() + value.size()) {
                visit(code);
            }
        }
        if (separator == std::string_view::npos) {
            break;
        }
        values.remove_prefix(separator + 1);
    }
}

template <class Visit>
void fieldCodes(const OGRFeature& feature, const char* field, Visit visit) {
    const int index = fieldIndex(feature, field);
    if (index < 0) {
        return;
    }
    switch (feature.GetFieldDefnRef(index)->GetType()) {
    case OFTStringList:
        for (auto value = feature.GetFieldAsStringList(index); value && *value; ++value) {
            textCodes(*value, visit);
        }
        break;
    case OFTIntegerList: {
        int count{};
        const int* values = feature.GetFieldAsIntegerList(index, &count);
        for (int i = 0; i < count; ++i) {
            visit(values[i]);
        }
        break;
    }
    case OFTInteger:
        visit(feature.GetFieldAsInteger(index));
        break;
    case OFTInteger64: {
        const auto value = feature.GetFieldAsInteger64(index);
        if (std::in_range<int>(value)) visit(static_cast<int>(value));
        break;
    }
    case OFTString:
        textCodes(feature.GetFieldAsString(index), visit);
        break;
    default:
        break;
    }
}

} // namespace chart::enc_codes
