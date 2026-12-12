/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string_view>

namespace chart {

// The standardized portrayal pixel is 0.28 mm. Its ground footprint is
// independent of device DPI, framebuffer scaling, and symbol artwork size.
inline constexpr double metresPerDisplayPixel = 0.00028;

enum class DeclutterMode : std::uint8_t { standard, overview, full };
enum class ScaleSource : std::uint8_t { none, s57, s101 };
enum class VisibilityClass : std::uint8_t {
    unclassified, hazard, landfall, offshoreAid, channelAid, routing, majorGeographic, geographic,
    sounding, localMark, notice, infrastructure, lightText, annotation
};

struct VisibilitySettings {
    DeclutterMode mode{DeclutterMode::standard};
    float symbolDensity{1.0F};
    float soundingDensity{1.0F};

    bool operator==(const VisibilitySettings&) const = default;
};

// Every value is local to a prepared feature range. Denominators describing
// producer/rule constraints and optional ground resolutions are independent.
struct VisibilityMetadata {
    std::uint64_t feature{};
    std::uint64_t parent{};
    std::uint32_t sourceScale{};
    std::uint32_t ruleScale{};
    float fallbackMpp{};
    float compilationMpp{};
    VisibilityClass category{};
    ScaleSource source{};
    bool mandatory{};
    bool dependentGeometry{};
    bool ruleOverridesSource{};
    bool isolatedSounding{};

    bool operator==(const VisibilityMetadata&) const = default;
};

enum class VisibilityRejection : std::uint8_t {
    none, sourceScale, ruleScale, compilationScale, semanticScale, displayMode
};

inline constexpr float maximumVisibilityDensity = 2.0F;
inline constexpr double optionalVisibilityHysteresis = 1.12;

// Maximum Standard/Overview visibility across all supported densities and
// including the outward hysteresis band, rounded up for a safe coarse cull.
inline float optionalVisibilityUpperBound(const VisibilityMetadata& feature) {
    if (feature.mandatory) return 0;
    auto limit = feature.compilationMpp;
    if (feature.sourceScale == 0 && feature.fallbackMpp > 0) {
        limit = limit > 0 ? std::min(limit, feature.fallbackMpp) : feature.fallbackMpp;
    }
    const auto bound = limit * (maximumVisibilityDensity * optionalVisibilityHysteresis);
    if (!(bound > 0 && bound <= std::numeric_limits<float>::max())) return 0;
    const auto value = static_cast<float>(bound);
    return value < bound ? std::nextafter(value, std::numeric_limits<float>::infinity()) : value;
}

inline constexpr std::string_view visibilityReason(VisibilityRejection rejection) {
    switch (rejection) {
    case VisibilityRejection::none: return "visible";
    case VisibilityRejection::sourceScale: return "source SCAMIN or scaleMinimum";
    case VisibilityRejection::ruleScale: return "portrayal scale restriction";
    case VisibilityRejection::compilationScale: return "compilation-scale generalization";
    case VisibilityRejection::semanticScale: return "semantic visibility limit";
    case VisibilityRejection::displayMode: return "overview mode";
    }
    return "unknown";
}

inline VisibilityRejection visibilityDecision(const VisibilityMetadata& feature, double groundMpp,
                                              const VisibilitySettings& settings, bool previouslyVisible = false) {
    if (!(std::isfinite(groundMpp) && groundMpp > 0)) return VisibilityRejection::none;
    const auto scaleRejects = [groundMpp](std::uint32_t denominator) {
        return denominator > 0 && groundMpp > denominator * metresPerDisplayPixel;
    };
    if (!feature.ruleOverridesSource && scaleRejects(feature.sourceScale)) return VisibilityRejection::sourceScale;
    if (scaleRejects(feature.ruleScale)) return VisibilityRejection::ruleScale;
    if (feature.mandatory || settings.mode == DeclutterMode::full) return VisibilityRejection::none;

    const auto configuredDensity = feature.category == VisibilityClass::sounding
        ? settings.soundingDensity : settings.symbolDensity;
    const auto density = std::isfinite(configuredDensity)
        ? std::clamp(configuredDensity, 0.25F, maximumVisibilityDensity) : 1.0F;
    const bool hasFallback = feature.sourceScale == 0 && feature.fallbackMpp > 0;
    const auto margin = density * (previouslyVisible ? optionalVisibilityHysteresis : 1.0);
    if (feature.compilationMpp > 0 && groundMpp > feature.compilationMpp * margin) {
        return VisibilityRejection::compilationScale;
    }
    if (hasFallback && groundMpp > feature.fallbackMpp * margin) return VisibilityRejection::semanticScale;
    if (settings.mode == DeclutterMode::overview && feature.fallbackMpp > 0 &&
        feature.category != VisibilityClass::majorGeographic && feature.category != VisibilityClass::routing &&
        groundMpp > feature.fallbackMpp * 0.55 * margin) {
        return VisibilityRejection::displayMode;
    }
    return VisibilityRejection::none;
}

// Larger ranks win collision arbitration. Paint priorities stay with the
// underlying portrayal instructions, including when labels are moved.
inline int visibilityPriority(const VisibilityMetadata& feature, double groundMpp) {
    if (feature.mandatory) return 1000;
    switch (feature.category) {
    case VisibilityClass::hazard: return 900;
    case VisibilityClass::landfall: return 820;
    case VisibilityClass::routing: return 800;
    case VisibilityClass::offshoreAid: return 750;
    case VisibilityClass::channelAid: return 700;
    case VisibilityClass::notice: return 660;
    case VisibilityClass::localMark: return 600;
    case VisibilityClass::majorGeographic: return groundMpp >= 500 ? 850 : 575;
    case VisibilityClass::sounding: return 550;
    case VisibilityClass::geographic: return groundMpp >= 500 ? 620 : 475;
    case VisibilityClass::infrastructure: return 425;
    case VisibilityClass::lightText: return 400;
    case VisibilityClass::annotation: return 300;
    case VisibilityClass::unclassified: return 0;
    }
    return 0;
}

} // namespace chart
