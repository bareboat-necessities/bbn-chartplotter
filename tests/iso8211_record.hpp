/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

using Iso8211Fields = std::vector<std::pair<std::string_view, std::string>>;

// One record of an ISO 8211 file. Type L describes the fields of the D records.
inline std::string iso8211Record(char type, const Iso8211Fields& fields = {}) {
    const auto decimal = [](std::size_t number) {
        auto digits = std::to_string(number);
        return std::string(5 - digits.size(), '0') + digits;
    };
    constexpr char fieldTerminator = '\x1e';
    std::string directory, payload;
    for (const auto& [tag, value] : fields) {
        directory += tag;
        directory += decimal(value.size() + 1);
        directory += decimal(payload.size());
        payload += value;
        payload += fieldTerminator;
    }
    directory += fieldTerminator;
    std::string leader(24, ' ');
    leader.replace(0, 5, decimal(leader.size() + directory.size() + payload.size()));
    if (type == 'L') leader.replace(5, 15, "3LE1 09      ! ");
    leader[6] = type;
    leader.replace(12, 5, decimal(leader.size() + directory.size()));
    leader.replace(20, 4, "5504");
    return leader + directory + payload;
}
