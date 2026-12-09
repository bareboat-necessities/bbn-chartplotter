/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <glib.h>

#include <string>
#include <string_view>

namespace chart {

inline std::string encoded_feature_name(std::string_view primary_name,
                                        std::string_view national_name = {}) {
    const auto normalize = [](std::string_view value) {
        std::string name;
        if (value.empty() || !g_utf8_validate(value.data(), value.size(), nullptr)) {
            return name;
        }

        bool space_pending = false;
        const char* const end = value.data() + value.size();
        for (const char* cursor = value.data(); cursor < end;) {
            const auto character = g_utf8_get_char(cursor);
            const char* const next = g_utf8_next_char(cursor);
            if (g_unichar_isspace(character) || g_unichar_iscntrl(character)) {
                space_pending = !name.empty();
            } else {
                if (space_pending) name.push_back(' ');
                name.append(cursor, next - cursor);
                space_pending = false;
            }
            cursor = next;
        }
        return name;
    };

    auto name = normalize(primary_name);
    if (name.empty()) name = normalize(national_name);
    return name;
}

}  // namespace chart
