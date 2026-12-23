/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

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

struct VisibilityAssessment {
    // Source and rule limits use scale denominators. Optional limits use
    // ground metres per logical pixel, with the active density and hysteresis.
    double limit{};
    VisibilityRejection limitKind{};
    bool rejected{};

    [[nodiscard]] VisibilityRejection reason() const {
        return rejected ? limitKind : VisibilityRejection::none;
    }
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

inline VisibilityAssessment evaluateVisibility(const VisibilityMetadata& feature, double groundMpp,
                                               const VisibilitySettings& settings, bool previouslyVisible = false) {
    VisibilityAssessment assessment;
    if (!(std::isfinite(groundMpp) && groundMpp > 0)) return assessment;
    double strictestGroundMpp = std::numeric_limits<double>::infinity();
    const auto rejects = [&](VisibilityRejection kind, double limit, double limitMpp) {
        if (!(limitMpp > 0)) return false;
        const bool rejected = groundMpp > limitMpp;
        if (rejected || limitMpp < strictestGroundMpp) {
            assessment = {limit, kind, rejected};
            strictestGroundMpp = limitMpp;
        }
        return rejected;
    };
    if ((!feature.ruleOverridesSource && rejects(VisibilityRejection::sourceScale, feature.sourceScale,
             feature.sourceScale * metresPerDisplayPixel)) ||
        rejects(VisibilityRejection::ruleScale, feature.ruleScale, feature.ruleScale * metresPerDisplayPixel) ||
        feature.mandatory || settings.mode == DeclutterMode::full) return assessment;

    const auto configuredDensity = feature.category == VisibilityClass::sounding
        ? settings.soundingDensity : settings.symbolDensity;
    const auto density = std::isfinite(configuredDensity)
        ? std::clamp(configuredDensity, 0.25F, maximumVisibilityDensity) : 1.0F;
    const auto margin = density * (previouslyVisible ? optionalVisibilityHysteresis : 1.0);
    const auto rejectsOptional = [&](VisibilityRejection kind, double effectiveMpp) {
        return rejects(kind, effectiveMpp, effectiveMpp);
    };
    if (rejectsOptional(VisibilityRejection::compilationScale, feature.compilationMpp * margin)) return assessment;
    if (feature.sourceScale == 0 && rejectsOptional(VisibilityRejection::semanticScale, feature.fallbackMpp * margin)) {
        return assessment;
    }
    if (settings.mode == DeclutterMode::overview && feature.fallbackMpp > 0 &&
        feature.category != VisibilityClass::majorGeographic && feature.category != VisibilityClass::routing) {
        rejectsOptional(VisibilityRejection::displayMode, feature.fallbackMpp * 0.55 * margin);
    }
    return assessment;
}

inline VisibilityRejection visibilityDecision(const VisibilityMetadata& feature, double groundMpp,
                                             const VisibilitySettings& settings, bool previouslyVisible = false) {
    return evaluateVisibility(feature, groundMpp, settings, previouslyVisible).reason();
}

// Lights, buoys and beacons that guide a vessel. Local marks stay optional.
inline bool isNavigationAid(VisibilityClass category) {
    return category == VisibilityClass::landfall || category == VisibilityClass::offshoreAid ||
        category == VisibilityClass::channelAid;
}

// Up to this scale, and at any scale in Full mode, every eligible aid is drawn.
// On wider views an aid yields only to another aid.
inline constexpr double everyAidGroundMpp = 5.0;

inline bool showsEveryAid(double groundMpp, DeclutterMode mode) {
    return mode == DeclutterMode::full || groundMpp <= everyAidGroundMpp;
}

// Up to this scale, and at any scale in Full mode, every eligible hazard is
// drawn. On wider views a hazard yields only to another hazard.
inline constexpr double everyHazardGroundMpp = 25.0;

inline bool showsEveryHazard(double groundMpp, DeclutterMode mode) {
    return mode == DeclutterMode::full || groundMpp <= everyHazardGroundMpp;
}

// Depths of drawn hazards are placed after every mark and before any area
// name or ordinary sounding.
inline constexpr int hazardDepthPriority = 595;

// Larger ranks win collision arbitration. Paint priorities stay with the
// underlying portrayal instructions, including when labels are moved.
inline int visibilityPriority(const VisibilityMetadata& feature, double groundMpp) {
    if (feature.mandatory) return 1000;
    switch (feature.category) {
    case VisibilityClass::hazard: return 900;
    case VisibilityClass::landfall: return 820;
    case VisibilityClass::offshoreAid: return 750;
    case VisibilityClass::channelAid: return 700;
    case VisibilityClass::notice: return 660;
    case VisibilityClass::localMark: return 600;
    // Area names and symbols must never hide a charted aid or notice mark.
    // On regional views, routeing still outranks ordinary place names.
    case VisibilityClass::routing: return groundMpp >= 500 ? 640 : 590;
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
