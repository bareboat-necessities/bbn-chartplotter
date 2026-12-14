/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vertical_datum.hpp"

#include <array>
#include <charconv>

namespace chart {
namespace {

// S-57 Edition 3.1, Appendix A, attribute VERDAT.
constexpr std::array<const char*, 31> verdatNames{
    nullptr, "MLWS", "MLLWS", "MSL", "LLW", "MLW", "LLWS", "AMLWS", "ISLW", "LWS", "ALAT", "NLLW", "MLLW", "LW",
    "AMLW", "AMLLW", "MHW", "MHWS", "HW", "AMSL", "HWS", "MHHW", "ESLW", "LAT", "local datum", "IGLD 1985", "MWL",
    "LLWLT", "HHWLT", "NHHW", "HAT"};
// VERDAT 24, "local datum", names no reproducible surface.
constexpr long localDatum = 24;

} // namespace

VerticalDatum VerticalDatum::unknown(std::string_view source) {
    return {"unknown:" + std::string(source)};
}

VerticalDatum VerticalDatum::s57(long verdat, std::string_view source) {
    if (verdat < 1 || verdat >= static_cast<long>(verdatNames.size()) || verdat == localDatum) {
        return unknown(source);
    }
    return {"S57:" + std::to_string(verdat)};
}

VerticalDatum VerticalDatum::regional(std::string_view identifier) {
    return identifier.empty() ? unknown("unnamed-region") : VerticalDatum{"regional:" + std::string(identifier)};
}

bool VerticalDatum::known() const {
    return !id.empty() && !id.starts_with("unknown");
}

std::string VerticalDatum::name() const {
    if (id == "NAVD88") return "NAVD 88";
    if (id == "EGM96" || id == "EGM2008") return id;
    if (id.starts_with("ellipsoid:")) return id.substr(10) + " ellipsoid";
    if (id.starts_with("regional:")) return id.substr(9);
    if (id.starts_with("local:")) return id.substr(6);
    if (id.starts_with("S57:")) {
        long code{};
        const auto text = std::string_view(id).substr(4);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), code);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() &&
            code > 0 && code < static_cast<long>(verdatNames.size())) {
            return verdatNames[static_cast<std::size_t>(code)];
        }
    }
    return known() ? id : "unknown datum";
}

} // namespace chart
