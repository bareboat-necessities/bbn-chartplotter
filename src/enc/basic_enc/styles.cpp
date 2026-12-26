/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

void checkStop(const std::stop_token& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("ENC preprocessing canceled");
    }
}

std::optional<double> number(const OGRFeature& feature, const char* field) {
    const int index = feature.GetFieldIndex(field);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const double value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) ? std::optional{value} : std::nullopt;
}

Color depthColor(const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour) {
    auto depth = number(feature, "DRVAL1");
    if (!depth) {
        return covered;
    }
    if (*depth < 0) {
        return color(120, 183, 150);
    }
    switch (depthShade(*depth, number(feature, "DRVAL2"), settings, safetyContour)) {
    case DepthShade::veryShallow: return color(130, 189, 255);
    case DepthShade::mediumShallow: return color(145, 198, 250);
    case DepthShade::mediumDeep: return color(151, 202, 251);
    case DepthShade::deep: return deep;
    }
    return deep;
}

bool renderedLayer(std::string_view name) {
    return !name.starts_with("M_") && name != "DSID" && name != "SOUNDG" && !name.starts_with('$');
}

namespace {

// A NEWOBJ record brings its own drawing instruction, such as LS(DASH,2,CHMGD).
Style lineInstruction(const OGRFeature& feature) {
    const auto index = enc_codes::fieldIndex(feature, "SYMINS");
    const std::string_view text = index < 0 ? "" : feature.GetFieldAsString(index);
    if (!text.starts_with("LS(")) return {};
    const auto pattern = text.starts_with("LS(DASH") ? LinePattern::dashed :
        text.starts_with("LS(DOTT") ? LinePattern::dotted : LinePattern::solid;
    const auto comma = text.find(',');
    const bool wide = comma != text.npos && comma + 1 < text.size() && text[comma + 1] > '1' && text[comma + 1] <= '9';
    return {Pass::routes, 0, regulation, wide ? 2.0F : 1.1F, Mark::none, true, pattern};
}

} // namespace

Style styleFor(std::string_view name, const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour) {
    if (name == "DEPARE") {
        return {Pass::depths, depthColor(feature, settings, safetyContour)};
    }
    if (name == "DRGARE") {
        return {Pass::dredged, depthColor(feature, settings, safetyContour), depthContour, 1.0F, Mark::none, false, LinePattern::dashed};
    }
    if (name == "DEPCNT") {
        const auto depth = number(feature, "VALDCO");
        if (depth == safetyContour) return {Pass::contours, 0, ink, 2.2F};
        const bool shallow = depth == settings.shallow_contour;
        return {Pass::contours, 0, shallow ? shore : depthContour, shallow ? 1.15F : 0.85F};
    }
    if (name == "NEWOBJ") return lineInstruction(feature);
    if (name == "SLCONS") {
        const auto condition = number(feature, "CONDTN");
        const auto water = number(feature, "WATLEV");
        const auto category = number(feature, "CATSLC");
        const bool submerged = water && (*water == 3 || *water == 4);
        const bool awash = water && *water == 5;
        const bool incomplete = condition && (*condition == 1 || *condition == 2 || *condition == 5);
        const bool wharf = category && (*category == 6 || *category == 15 || *category == 16);
        const bool pier = category && (*category == 4 || *category == 5 || *category == 6 ||
                                      *category == 15 || *category == 16 || *category == 22);
        Color fill = pier ? dockFill : landFill;
        if (submerged || awash) {
            fill = color(152, 182, 203);
        }
        const auto pattern = awash ? LinePattern::dotted :
            submerged || incomplete ? LinePattern::dashed : LinePattern::solid;
        const float width = incomplete ? 1.0F : wharf && !submerged && !awash ? 3.0F : 1.6F;
        return {Pass::structures, fill, shore, width, Mark::none, false, pattern};
    }
    if (name.starts_with("BOY")) {
        return {.mark = Mark::buoy};
    }
    if (name.starts_with("BCN")) {
        return {.mark = Mark::beacon};
    }
    static const std::unordered_map<std::string_view, Style> styles{
        {"UNSARE", {Pass::depths, outside}},
        {"LNDARE", {Pass::land, landFill}},
        {"COALNE", {Pass::shoreline, 0, shore, 1.25F}},
        {"FLODOC", {Pass::structures, dockFill, shore, 1.5F}},
        {"PONTON", {Pass::structures, dockFill, shore, 1.5F, Mark::none, true}},
        {"DRYDOC", {Pass::structures, dockFill, shore, 1.5F}},
        {"DYKCON", {Pass::structures, landFill, shore}},
        {"DAMCON", {Pass::structures, landFill, shore}},
        {"CAUSWY", {Pass::structures, landFill, shore}},
        {"BRIDGE", {Pass::structures, 0, shore, 2.6F}},
        {"GATCON", {Pass::structures, dockFill, shore, 1.4F, Mark::structure}},
        {"FORSTC", {Pass::structures, landDetail, shore, 1.2F, Mark::structure, true}},
        {"HULKES", {Pass::structures, dockFill, shore, 1.2F, Mark::structure}},
        {"SILTNK", {Pass::structures, landDetail, shore, 1.0F, Mark::structure, true}},
        {"CONVYR", {Pass::structures, 0, shore, 1.2F, Mark::none, true}},
        {"TUNNEL", {Pass::structures, 0, routeBoundary, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"BUAARE", {Pass::structures, color(225, 201, 131), 0, 1, Mark::none, true}},
        {"BUISGL", {Pass::structures, landDetail, landDetail, 1, Mark::structure, true}},
        {"LAKARE", {Pass::structures, deep, shore}},
        {"RIVERS", {Pass::structures, deep, shore}},
        {"CANALS", {Pass::structures, deep, shore}},
        {"DOCARE", {Pass::structures, deep, shore}},
        {"LOKBSN", {Pass::structures, deep, shore}},
        {"ROADWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"RAILWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"LNDMRK", {Pass::structures, landDetail, landDetail, 1, Mark::landmark, true}},
        {"OFSPLF", {Pass::structures, 0, shore, 1, Mark::landmark}},
        {"CRANES", {.mark = Mark::structure}},
        {"CTRPNT", {.mark = Mark::structure}},
        {"LNDELV", {.mark = Mark::structure}},
        {"PYLONS", {.mark = Mark::structure}},
        {"PRDARE", {.mark = Mark::structure}},
        {"SLOTOP", {.mark = Mark::structure}},
        {"RADSTA", {.mark = Mark::structure}},
        {"RDOSTA", {.mark = Mark::structure}},
        {"CGUSTA", {.mark = Mark::structure}},
        {"RSCSTA", {.mark = Mark::structure}},
        {"SISTAT", {.mark = Mark::structure}},
        {"SISTAW", {.mark = Mark::structure}},
        {"HRBFAC", {.mark = Mark::structure}},
        {"SMCFAC", {.mark = Mark::structure}},
        {"FSHFAC", {.mark = Mark::structure}},
        {"MARCUL", {.mark = Mark::structure}},
        {"PILBOP", {Pass::routes, 0, regulation, 1.1F, Mark::pilot, true, LinePattern::dashed}},
        {"PILPNT", {.mark = Mark::pile, .details = true}},
        {"FAIRWY", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, true, LinePattern::dashed}},
        {"NAVLNE", {Pass::routes, 0, shore, 1.4F, Mark::none, true, LinePattern::dashDot}},
        {"RECTRC", {Pass::routes, 0, shore, 1.4F, Mark::none, true, LinePattern::dashDot}},
        {"FERYRT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, true, LinePattern::dotted}},
        {"TSSLPT", {Pass::routes, 0, purple}},
        {"TSSBND", {Pass::routes, 0, regulation, 1.3F, Mark::none, false, LinePattern::dashed}},
        {"TSSCRS", {Pass::routes, 0, purple}},
        {"TSSRON", {Pass::routes, 0, purple}},
        {"TSEZNE", {Pass::routes, 0, purple}},
        {"DWRTCL", {Pass::routes, 0, shore, 1.2F, Mark::none, false, LinePattern::dashDot}},
        {"DWRTPT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, false, LinePattern::dashed}},
        {"RESARE", {Pass::routes, 0, regulation, 1.25F, Mark::restricted, true, LinePattern::dashDot}},
        {"ACHARE", {Pass::routes, 0, regulation, 1.25F, Mark::anchor, true, LinePattern::dashed}},
        {"CTNARE", {Pass::routes, 0, regulation, 1.1F, Mark::restricted, true, LinePattern::dashed}},
        {"SPLARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"AIRARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"DMPGRD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"EXEZNE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"PRCARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"CBLARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"CBLOHD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"CBLSUB", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"PIPARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"PIPOHD", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"PIPSOL", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"LIGHTS", {.mark = Mark::light}},
        {"LITFLT", {.mark = Mark::lightFloat}},
        {"LITVES", {.mark = Mark::lightVessel}},
        {"TOPMAR", {.mark = Mark::topmark}},
        {"DAYMAR", {.mark = Mark::daymark}},
        {"MORFAC", {.mark = Mark::mooring}},
        {"ACHBRT", {Pass::routes, 0, regulation, 1.1F, Mark::anchor, true, LinePattern::dashed}},
        {"BERTHS", {Pass::structures, 0, shore, 1.3F, Mark::berth, true}},
        {"FOGSIG", {.mark = Mark::fogSignal}},
        {"RTPBCN", {.mark = Mark::radarBeacon}},
        {"UWTROC", {Pass::hazards, 0, danger, 1.3F, Mark::rock}},
        {"WRECKS", {Pass::hazards, 0, danger, 1.3F, Mark::wreck}},
        {"OBSTRN", {Pass::hazards, 0, danger, 1.3F, Mark::obstruction}},
        {"FOULAR", {Pass::hazards, 0, danger, 1, Mark::obstruction}},
    };
    const auto style = styles.find(name);
    return style == styles.end() ? Style{} : style->second;
}

GeosContext::GeosContext() {
    if (!handle) {
        throw std::runtime_error("Cannot initialize the GEOS geometry engine");
    }
}

Point referenceCoordinates(GDALDataset& dataset, const std::stop_token& stop) {
    for (int index = -1; index < dataset.GetLayerCount(); ++index) {
        auto* layer = index == -1 ? dataset.GetLayerByName("M_COVR") : dataset.GetLayer(index);
        if (!layer || (index >= 0 && !renderedLayer(layer->GetName()) &&
                       std::string_view(layer->GetName()) != "SOUNDG")) {
            continue;
        }
        layer->ResetReading();
        for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer->GetNextFeature())) {
            checkStop(stop);
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty() ||
                (index == -1 && number(*feature, "CATCOV").value_or(1) != 1)) {
                continue;
            }
            OGREnvelope envelope;
            geometry->getEnvelope(&envelope);
            const double longitude = envelope.MaxX - envelope.MinX > 180 ? envelope.MaxX
                : (envelope.MinX + envelope.MaxX) * 0.5;
            const double latitude = (envelope.MinY + envelope.MaxY) * 0.5;
            if (std::isfinite(longitude) && std::isfinite(latitude)) {
                return {longitude, latitude};
            }
        }
    }
    throw std::runtime_error("The S-57 cell contains no geographic geometry");
}

std::uint32_t usageBand(const std::string& name, double intu) {
    if (intu >= 1 && intu <= 6) {
        return static_cast<std::uint32_t>(intu);
    }
    if (name.size() >= 3 && name[2] >= '1' && name[2] <= '6') {
        return static_cast<std::uint32_t>(name[2] - '0');
    }
    return 0;
}

std::optional<ReliefAid> reliefAid(std::string_view name, const OGRFeature& feature) {
    if (name.starts_with("BOY") || name == "LITFLT" || name == "LITVES") return ReliefAid::floating;
    if (name == "MORFAC") {
        const int index = enc_codes::fieldIndex(feature, "CATMOR");
        if (index >= 0 && feature.GetFieldAsInteger(index) == 7) return ReliefAid::floating;
        return std::nullopt;
    }
    if (name.starts_with("BCN")) return ReliefAid::beacon;
    if (name == "LIGHTS") return ReliefAid::light;
    if (name == "LNDMRK" || name == "BUISGL") return ReliefAid::structure;
    return std::nullopt;
}

std::uint64_t featureIdentity(std::string_view name) {
    if (name.size() == 16) {
        std::uint64_t result{};
        const auto [end, error] = std::from_chars(name.data(), name.data() + name.size(), result, 16);
        if (error == std::errc{} && end == name.data() + name.size()) return result;
    }
    // CM93 and community charts name their objects in other ways. An FNV-1a
    // hash keeps their links. Zero stands for an object without a name.
    if (name.empty()) return 0;
    std::uint64_t hash = 14'695'981'039'346'656'037ULL;
    for (const auto value : name) hash = (hash ^ static_cast<std::uint8_t>(value)) * 1'099'511'628'211ULL;
    return hash;
}

std::optional<Point> associationAnchor(const OGRGeometry* geometry) {
    if (!geometry || wkbFlatten(geometry->getGeometryType()) != wkbPoint || geometry->IsEmpty()) return {};
    const auto& point = *geometry->toPoint();
    if (!std::isfinite(point.getX()) || !std::isfinite(point.getY()) || std::abs(point.getY()) > 90) return {};
    return Point{point.getX(), point.getY()};
}

} // namespace basic_enc_detail

} // namespace chart
