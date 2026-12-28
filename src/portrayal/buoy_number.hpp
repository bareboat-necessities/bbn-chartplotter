#pragma once

#include <string_view>

namespace chart {

// NOAA often prefixes the painted identifier with the waterway and aid type.
// Keep leading zeroes and letter suffixes. Never infer a number from a record ID.
inline std::string_view buoyNumber(std::string_view name) {
    auto token = name.substr(name.find_last_of(" \t") + 1);
    if (token.size() >= 2 && (token.front() == '"' || token.front() == '\'') && token.back() == token.front()) {
        token.remove_prefix(1);
        token.remove_suffix(1);
    }
    if (token.starts_with('#')) token.remove_prefix(1);
    if (token.empty() || token.size() > 8 || token.find_first_of("0123456789") == token.npos ||
        token.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz-") != token.npos) {
        return {};
    }
    return token;
}

} // namespace chart
