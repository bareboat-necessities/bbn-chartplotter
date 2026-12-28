/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

std::uint32_t visibilityDenominator(std::string_view value) {
    const auto scale = number<double>(value);
    return scale && *scale >= 1 && *scale < catalogueScaleInfinity && std::trunc(*scale) == *scale
        ? static_cast<std::uint32_t>(*scale) : 0U;
}

bool hasCategory(const EncPoint& point, Field attribute, std::initializer_list<int> codes) {
    auto values = unwrapped_list(get(point, attribute));
    while (!values.empty()) {
        const auto delimiter = values.find(',');
        if (const auto value = number<int>(values.substr(0, delimiter));
            value && std::ranges::find(codes, *value) != codes.end()) return true;
        if (delimiter == std::string_view::npos) break;
        values.remove_prefix(delimiter + 1);
    }
    return false;
}

std::uint64_t stableIdentity(std::string_view name, std::string_view type, float x, float y, std::uint32_t record) {
    std::uint64_t hash = 14'695'981'039'346'656'037ULL;
    const auto byte = [&](std::uint8_t value) { hash = (hash ^ value) * 1'099'511'628'211ULL; };
    for (const auto value : type) byte(static_cast<std::uint8_t>(value));
    byte(0);
    if (!name.empty()) {
        for (const auto value : name) byte(static_cast<std::uint8_t>(value));
    } else {
        for (const auto word : {std::bit_cast<std::uint32_t>(x + 0.0F), std::bit_cast<std::uint32_t>(y + 0.0F), record}) {
            for (unsigned shift = 0; shift < 32; shift += 8) byte(static_cast<std::uint8_t>(word >> shift));
        }
    }
    return hash == 0 ? 1 : hash;
}

std::uint64_t pointIdentity(const EncPoint& point) {
    // Synthetic fairway captions can span several polygons and chart cells.
    // Share their display identity while keeping source records for picking.
    if (point.acronym == "NEWOBJ" && get(point, "ENC_PLACE_CLASS") == "FAIRWY") {
        const auto name = get(point, "ENC_PLACE_NAME");
        if (!name.empty()) return stableIdentity(name, "FAIRWY", 0, 0, 0);
    }
    auto id = get(point, "PORTRAYAL_FEATURE_ID");
    if (id.empty() && point.acronym != "NEWOBJ") id = get(point, "LNAM");
    return stableIdentity(id,
                          point.acronym, point.x, point.y, point.source_record);
}

double nominalRange(const EncPoint& point) {
    return number<double>(get(point, "VALNMR")).value_or(
        number<double>(get(point, "PORTRAYAL_NOMINAL_RANGE")).value_or(0));
}

std::optional<float> hazardRank(const EncPoint& point) {
    if (point.acronym != "WRECKS" && point.acronym != "UWTROC" && point.acronym != "OBSTRN") return std::nullopt;
    auto depth = number<float>(get(point, "VALSOU"));
    if (depth && !std::isfinite(*depth)) depth.reset();
    // Dries, awash, or always above water. Those with greater drying heights come first.
    if (hasCategory(point, "WATLEV", {1, 2, 4, 5}) || (depth && *depth < 0)) return -1000.F + depth.value_or(0.F);
    if (depth) return *depth;
    // The catalogue also assumes at least this clearance over such wrecks.
    if (point.acronym == "WRECKS" && hasCategory(point, "CATWRK", {1})) return 20.1F;
    return -500.F;
}

SemanticLimit classify(const EncPoint& point, unsigned usageBand, bool inland) {
    using enum VisibilityClass;
    const auto placeClass = get(point, "ENC_PLACE_CLASS");
    const auto acronym = placeClass.empty() ? std::string_view{point.acronym} : placeClass;
    const bool offshore = !inland && usageBand >= 1 && usageBand <= 3;
    // S-101 marks at one position often have no link to each other. Marks of the aid classes still show together.
    const auto minorAid = placeClass.empty() && native_mark(point) ? channelAid : localMark;
    if (acronym == "LIGHTS") {
        const auto range = nominalRange(point);
        const auto characteristic = number<int>(get(point, "LITCHR")).value_or(0);
        if (hasCategory(point, "CATLIT", {5, 6, 7, 8, 9, 11}) || hasCategory(point, "STATUS", {4, 8, 11})) {
            return {minorAid, 3};
        }
        if (hasCategory(point, "CATLIT", {1, 4, 12, 13, 14, 15, 16})) return {channelAid, inland ? 10.F : 20.F};
        if (offshore && range >= 20 && range <= 100 && characteristic != 12) return {landfall, 500, 32};
        if (!inland && range >= 10 && range <= 100) return {offshoreAid, 150, 20};
        if (!inland && (offshore || range >= 4)) return {channelAid, 10};
        return {minorAid, 3};
    }
    if (acronym == "LITVES" || acronym == "LITFLT" || acronym == "RTPBCN") {
        return {offshoreAid, offshore ? 150.F : 25.F, 16};
    }
    if (acronym == "BOYISD" || acronym == "BOYSAW" || acronym == "BCNISD" || acronym == "BCNSAW") {
        return {offshoreAid, offshore ? (acronym.starts_with("BOY") ? 100.F : 50.F) : (inland ? 12.F : 25.F), 12};
    }
    if (acronym == "BOYCAR" || acronym == "BCNCAR") {
        const bool cardinal = hasCategory(point, "CATCAM", {1, 2, 3, 4});
        return {offshoreAid, inland ? 12.F : (offshore || cardinal ? 50.F : 25.F), 12};
    }
    if (acronym == "BOYLAT" || acronym == "BCNLAT") {
        const bool preferred = hasCategory(point, "CATLAM", {3, 4});
        const float limit = preferred || (usageBand > 0 && usageBand < 5) ? 20.F : 5.F;
        return {channelAid, inland ? std::max(8.F, limit) : limit};
    }
    if (acronym == "BOYSPP" || acronym == "BCNSPP") {
        const auto* type = feature_code(point);
        if ((type && std::string_view{type} == "EmergencyWreckMarkingBuoy") ||
            hasCategory(point, "CATSPM", {1, 15, 19, 27, 32, 45})) return {offshoreAid, offshore ? 50.F : 20.F};
        if (hasCategory(point, "CATSPM", {16, 41})) return {channelAid, 20};
        return {minorAid, inland ? 5.F : 10.F};
    }
    if (acronym == "WRECKS" || acronym == "UWTROC" || acronym == "OBSTRN") {
        const auto depth = number<double>(get(point, "VALSOU"));
        const auto surrounding = number<double>(get(point, "SURROUNDING_DEPTH"));
        const bool doubtful = hasCategory(point, "QUASOU", {3, 4, 7, 8, 9}) || hasCategory(point, "STATUS", {18});
        const bool exposed = hasCategory(point, "WATLEV", {1, 2, 4, 5}) || hasCategory(point, "EXPSOU", {2});
        const bool significant = exposed || hasCategory(point, "CATWRK", {2, 4, 5}) ||
            hasCategory(point, "CATOBS", {9}) || (depth && *depth <= std::max(10.0, point.safety_contour)) ||
            (depth && surrounding && *surrounding - *depth >= 5);
        const bool knownNonDangerous = !significant && depth && !doubtful && hasCategory(point, "CATWRK", {1});
        if (knownNonDangerous) return {localMark, 20};
        return {hazard, offshore && significant ? 500.F : 100.F, 20};
    }
    if (acronym == "SEAARE" || acronym == "LNDRGN" || acronym == "LNDARE" || acronym == "LAKARE" ||
        acronym == "BUAARE" || acronym == "IslandGroup") {
        if (usageBand > 0 && usageBand <= 2 && !inland) return {majorGeographic, 6'000, 48};
        return {geographic, acronym == "SEAARE" ? 600.F : 120.F, 24};
    }
    if (acronym == "HRBARE" || acronym == "HRBFAC" || acronym == "RIVERS" || acronym == "CANALS") {
        return {geographic, offshore ? 200.F : 35.F, 16};
    }
    if (acronym.starts_with("TSS") || acronym.starts_with("DWR") ||
        acronym == "RCTLPT" || acronym == "RECTRC" || acronym == "RCRTCL" || acronym == "NAVLNE" ||
        acronym == "TWRTPT" || acronym == "PRCARE" || acronym == "FAIRWY" || acronym == "PILBOP" ||
        acronym == "ACHARE" || acronym == "MooringArea") {
        return {routing, offshore ? 500.F : (inland ? 25.F : 60.F), 20};
    }
    if (acronym == "OFSPLF") return {offshoreAid, offshore ? 500.F : 80.F, 20};
    if (acronym == "LNDMRK" && hasCategory(point, "CATLMK", {17})) return {offshoreAid, offshore ? 150.F : 40.F, 20};
    if (acronym.starts_with("osea:")) {
        // Community objects without an S-101 class. Their producer scale
        // decides first, and these limits apply when it is missing.
        const auto type = acronym.substr(5);
        if (type == "NoticeMark") return {notice, 3};
        if (type == "Shoal" || type == "CoastalRock") return {hazard, 20, 20};
        if (type == "IntertidalArea" || type == "Water" || type == "Waterway") return {geographic, 35, 16};
        if (type == "CrewService" || type == "SafetyEquipment") return {annotation, 3};
        return {localMark, 8};
    }
    if (acronym == "NOTMRK" || acronym == "DISMAR") return {notice, acronym == "NOTMRK" ? 3.F : 5.F};
    if (acronym == "MORFAC" || acronym == "BERTHS" || acronym == "ACHBRT") return {infrastructure, 1};
    if (acronym == "BRIDGE") return {infrastructure, inland ? 20.F : 10.F};
    if (acronym == "TOPMAR" || acronym == "DAYMAR" || acronym == "FOGSIG" || acronym == "RADRFL" ||
        acronym == "RETRFL" || acronym.starts_with("BCN") || acronym.starts_with("BOY")) {
        return {minorAid, 5};
    }
    if (point.s101_type == "PhysicalAISAidToNavigation") return {minorAid, 15};
    return {annotation, inland ? 5.F : 15.F};
}

float compilationLimit(float compilationScale, SemanticLimit limit, bool inland) {
    if (!(std::isfinite(compilationScale) && compilationScale >= 1000)) return 0;
    const auto fromChart = static_cast<float>(compilationScale * metresPerDisplayPixel) * limit.compilationFactor;
    // A detailed fallback cell can contribute significant regional features.
    // Bound the contextual limit for a coarse cell containing local details.
    const auto minimum = limit.metresPerPixel * (inland ? 1.F : 0.5F);
    return std::clamp(fromChart, minimum, 3 * limit.metresPerPixel);
}

bool oseaPassageLight(const EncPoint& point, std::uint32_t sourceScale) {
    return sourceScale >= 5'000'000 && community_mark(point) &&
        (point.acronym == "LIGHTS" || !get(point, "PORTRAYAL_LIGHTHOUSE").empty());
}

VisibilityMetadata pointVisibility(const EncPoint& point, float compilationScale, unsigned usageBand, bool inland) {
    const auto originalScale = get(point, "PORTRAYAL_SOURCE_SCALE");
    const auto source = visibilityDenominator(originalScale.empty() ? get(point, "SCAMIN") : originalScale);
    const bool passageLight = oseaPassageLight(point, source);
    const auto limits = passageLight ? SemanticLimit{VisibilityClass::landfall, 500, 32} :
        classify(point, usageBand, inland);
    auto rule = visibilityDenominator(get(point, "PORTRAYAL_RULE_SCALE"));
    if (point.acronym == "LNDELV" && community_mark(point)) {
        // A multi-role OSM landmark can inherit the SCAMIN of a major aid.
        // Limit its spot height independently, including both text labels.
        const auto height = number<double>(get(point, "ELEVAT")).value_or(0);
        const unsigned limit = height >= 1000 ? 120000 : height >= 200 ? 65000 : 30000;
        rule = rule ? std::min(rule, limit) : limit;
    }
    return {.feature = pointIdentity(point),
            .parent = number<std::uint64_t>(get(point, "PORTRAYAL_PARENT_FEATURE")).value_or(0),
            .sourceScale = source, .ruleScale = rule,
            .fallbackMpp = limits.metresPerPixel,
            .compilationMpp = passageLight ? 0.F : compilationLimit(compilationScale, limits, inland),
            .category = limits.type, .source = source == 0 ? ScaleSource::none :
                (point.native_s101 ? ScaleSource::s101 : ScaleSource::s57),
            .mandatory = get(point, "PORTRAYAL_DISPLAY_BASE") == "1",
            .ruleOverridesSource = get(point, "PORTRAYAL_UNBOUNDED_BASE") == "1"};
}

bool displayBase(std::string_view group) {
    // The loaded S-101 portrayal catalogue reserves 10000–19999 for Display Base.
    const auto code = number<int>(group.substr(0, group.find(',')));
    return code && *code >= 10'000 && *code < 20'000;
}

float drawingScale(const VisibilityMetadata& visibility) {
    const auto source = visibility.ruleOverridesSource ? 0.F : static_cast<float>(visibility.sourceScale);
    return stricter_scale_limit(source, static_cast<float>(visibility.ruleScale));
}

VisibilityMetadata annotationVisibility(VisibilityMetadata feature, bool lightDescription, bool name) {
    using enum VisibilityClass;
    const bool geographicName = name && (feature.category == majorGeographic || feature.category == geographic ||
                                        feature.category == routing || feature.category == infrastructure);
    feature.parent = feature.feature;
    feature.mandatory = false;
    if (geographicName) return feature;
    const float limit = lightDescription ? 5.F : (name ? 15.F : 10.F);
    feature.category = lightDescription ? lightText : annotation;
    feature.fallbackMpp = feature.fallbackMpp > 0 ? std::min(limit, feature.fallbackMpp) : limit;
    feature.compilationMpp = feature.compilationMpp > 0 ? std::min(2 * limit, feature.compilationMpp) : 2 * limit;
    return feature;
}

} // namespace point_detail

} // namespace chart
