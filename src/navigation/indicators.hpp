#pragma once

#include "core/chart_layers.hpp"
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>

namespace chart::navigation {

enum class ZoomLevel { normal, enlarged, warning, extreme };
struct Magnification {
    double factor{};
    ZoomLevel level{};
};

inline std::optional<Magnification> magnification(double native, double displayed,
                                                ZoomLevel previous = ZoomLevel::normal) {
    const double f = native / displayed;
    if (!(native > 0 && displayed > 0 && f > 0 && std::isfinite(f))) return {};
    // Enter at the published thresholds, release 3 percent below each.
    auto level = ZoomLevel::normal;
    if (f >= 10 || (previous >= ZoomLevel::extreme && f >= 9.7)) level = ZoomLevel::extreme;
    else if (f >= 4 || (previous >= ZoomLevel::warning && f >= 3.88)) level = ZoomLevel::warning;
    else if (f > 2 || (previous >= ZoomLevel::enlarged && f >= 1.94)) level = ZoomLevel::enlarged;
    return Magnification{f, level};
}

// Tenths matter only near the thresholds. Above them they would change on
// every frame of a zoom.
inline std::string magnificationText(double factor) {
    return factor < 9.95 ? std::format("{:.1f}", factor) : std::format("{:.0f}", factor);
}

inline SoundingUnit printedUnit(std::string_view value) {
    if (value == "METERS" || value == "METRES" || value == "METROS" || value == "M") return SoundingUnit::metres;
    if (value == "FEET" || value == "FT" || value == "PIES") return SoundingUnit::feet;
    if (value == "FATHOMS" || value == "BRAZAS" || value == "BRACAS") return SoundingUnit::fathoms;
    return SoundingUnit::any;
}

struct Units {
    std::optional<SoundingUnit> first;
    bool mixed{};
    void add(SoundingUnit unit) {
        if (!first) first = unit;
        else if (*first == SoundingUnit::any || unit == SoundingUnit::any) first = SoundingUnit::any;
        else if (*first != unit) mixed = true;
    }
    std::string_view label() const {
        if (!first) return {};
        if (mixed) return "MIXED UNITS";
        switch (*first) {
        case SoundingUnit::metres: return "METERS";
        case SoundingUnit::feet: return "FEET";
        case SoundingUnit::fathoms: return "FATHOMS";
        default: return "UNITS UNKNOWN";
        }
    }
};
}
