/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"
#include "enc/s57_crosswalk.hpp"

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
        return drying;
    }
    switch (depthShade(*depth, number(feature, "DRVAL2"), settings, safetyContour)) {
    case DepthShade::veryShallow: return shoalWater;
    case DepthShade::mediumShallow: return color(145, 198, 250);
    case DepthShade::mediumDeep: return color(167, 217, 251);
    case DepthShade::deep: return deep;
    }
    return deep;
}

bool isPoint(const OGRFeature& feature) {
    const auto* geometry = feature.GetGeometryRef();
    const auto type = geometry ? wkbFlatten(geometry->getGeometryType()) : wkbUnknown;
    return type == wkbPoint || type == wkbMultiPoint;
}

std::optional<double> hazardDepth(const OGRFeature& feature) {
    if (hasCode(feature, "QUASOU", 2) || hasCode(feature, "QUASOU", 5)) return std::nullopt;
    return number(feature, "VALSOU");
}

Color dangerWater(const OGRFeature& feature, double safetyContour) {
    const auto level = firstCode(feature, "WATLEV");
    if (level == 1 || level == 2) return landFill; // Dry at high water.
    if (level == 4) return drying;
    if (const auto depth = hazardDepth(feature)) {
        return *depth > safetyContour ? 0 : *depth < 0 ? drying : shoalWater;
    }
    const std::string_view name(feature.GetDefnRef()->GetName());
    constexpr int harmlessWreck = 1, foulGround = 7;
    const bool harmless = (name == "WRECKS" && firstCode(feature, "CATWRK") == harmlessWreck) ||
                          (name == "OBSTRN" && firstCode(feature, "CATOBS") == foulGround);
    return harmless ? 0 : shoalWater;
}

namespace {

// The kinds of restriction in RESTRN that S-52 tells apart.
void addRestrictions(const OGRFeature& feature, std::vector<Sign>& signs) {
    bool entry = false, anchoring = false, fishing = false, other = false;
    enc_codes::fieldCodes(feature, "RESTRN", [&](int code) {
        switch (code) {
        case 7: case 8: case 14: entry = true; break; // The last one is an area to be avoided.
        case 1: case 2: anchoring = true; break;
        case 3: case 4: case 5: case 6: case 24: fishing = true; break;
        default: other = true; break;
        }
    });
    if (entry) signs.push_back(Sign::noEntry);
    if (anchoring) signs.push_back(Sign::noAnchoring);
    if (fishing) signs.push_back(Sign::noFishing);
    if (other && !entry && !anchoring && !fishing) signs.push_back(Sign::restricted);
}

bool conservation(const OGRFeature& feature) {
    // Reserves and sanctuaries, and areas that are sensitive.
    return std::ranges::any_of(std::array{4, 5, 6, 7, 22, 23, 27, 28},
                               [&](int code) { return hasCode(feature, "CATREA", code); });
}

} // namespace

std::vector<Sign> signsFor(std::string_view name, const OGRFeature& feature) {
    static const std::unordered_map<std::string_view, Sign> classes{
        {"ACHARE", Sign::anchorage}, {"CTNARE", Sign::caution}, {"PRCARE", Sign::caution}, {"DMPGRD", Sign::caution},
        {"ICNARE", Sign::caution}, {"MIPARE", Sign::caution}, {"SUBTLN", Sign::caution}, {"OSPARE", Sign::caution},
        {"NEWOBJ", Sign::caution}, {"CBLARE", Sign::cable}, {"PIPARE", Sign::pipeline}, {"PIPSOL", Sign::pipeline},
        {"FSHGRD", Sign::fishing}, {"FSHFAC", Sign::fishStakes}, {"MARCUL", Sign::marineFarm},
        {"RDOCAL", Sign::callingPoint}, {"WATTUR", Sign::turbulence}, {"RAPIDS", Sign::turbulence},
        {"WATFAL", Sign::turbulence}, {"SNDWAV", Sign::sandWaves}, {"WEDKLP", Sign::weed}, {"SPRING", Sign::spring},
        {"LOGPON", Sign::floating}, {"OILBAR", Sign::floating}, {"ICEARE", Sign::ice}, {"LOCMAG", Sign::magneticAnomaly},
        {"SBDARE", Sign::ledge},
    };
    std::vector<Sign> signs;
    if (const auto known = classes.find(name); known != classes.end()) signs.push_back(known->second);
    constexpr int minefield = 14;
    if (name == "RESARE" && hasCode(feature, "CATREA", minefield)) signs.push_back(Sign::caution);
    addRestrictions(feature, signs);
    if (name == "RESARE" && signs.empty()) {
        signs.push_back(conservation(feature) ? Sign::information : Sign::restricted);
    }
    return signs;
}

std::optional<Flow> flowFor(std::string_view name, const OGRFeature& feature) {
    const auto bearing = number(feature, "ORIENT");
    if (!bearing || *bearing < 0 || *bearing > 360) return std::nullopt;
    if (name == "CURENT" || name == "TS_FEB" || name == "TSSLPT" || name == "RCTLPT") return Flow{*bearing, false};
    if (name != "DWRTPT" && name != "TWRTPT" && name != "FAIRWY") return std::nullopt;
    const auto traffic = firstCode(feature, "TRAFIC");
    if (traffic >= 1 && traffic <= 3) return Flow{*bearing, false};
    if (traffic == 4 || name == "TWRTPT") return Flow{*bearing, true};
    return std::nullopt;
}

bool renderedLayer(std::string_view name) {
    return !name.starts_with("M_") && name != "DSID" && name != "SOUNDG" && !name.starts_with('$');
}

namespace {

// A NEWOBJ record brings its own drawing instruction, such as LS(DASH,2,CHMGD).
// Any other new object may be a danger, unless it is only text.
Style newObjectStyle(const OGRFeature& feature) {
    const auto value = [&](const char* field) -> std::string_view {
        const auto index = enc_codes::fieldIndex(feature, field);
        return index < 0 ? "" : feature.GetFieldAsString(index);
    };
    const auto text = value("SYMINS");
    if (!text.starts_with("LS(")) {
        if (value("CLSNAM") == chartTextClass) return {};
        return {Pass::routes, 0, regulation, 1.3F, Mark::sign, false, LinePattern::dashed};
    }
    const auto pattern = text.starts_with("LS(DASH") ? LinePattern::dashed :
        text.starts_with("LS(DOTT") ? LinePattern::dotted : LinePattern::solid;
    const auto comma = text.find(',');
    const bool wide = comma != text.npos && comma + 1 < text.size() && text[comma + 1] > '1' && text[comma + 1] <= '9';
    return {Pass::routes, 0, regulation, wide ? 2.0F : 1.1F, Mark::none, true, pattern};
}

Style classStyle(std::string_view name, const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour) {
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
    if (name == "NEWOBJ") return newObjectStyle(feature);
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
    if (name == "WRECKS" || name == "OBSTRN") {
        const auto level = firstCode(feature, "WATLEV");
        const auto pattern = level == 1 || level == 2 ? LinePattern::solid :
            level == 4 ? LinePattern::dashed : LinePattern::dotted;
        return {Pass::hazards, dangerWater(feature, safetyContour), danger, 2.0F,
                name == "WRECKS" ? Mark::wreck : Mark::obstruction, false, pattern};
    }
    if (name == "SBDARE") {
        // A ledge of rock or coral that dries. The nature of other ground is only text.
        const bool hard = hasCode(feature, "NATSUR", 9) || hasCode(feature, "NATSUR", 14) || hasCode(feature, "NATSUR", 18);
        if (!hard || firstCode(feature, "WATLEV") != 4) return {};
        return {Pass::hazards, drying, landDetail, 1.2F, Mark::sign, false, LinePattern::dashed};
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
        {"LAKSHR", {Pass::shoreline, 0, shore, 1.25F}},
        {"RIVBNK", {Pass::shoreline, 0, shore, 1.25F}},
        {"CANBNK", {Pass::shoreline, 0, shore, 1.25F}},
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
        {"CONVYR", {Pass::structures, 0, shore, 1.2F}},
        {"TUNNEL", {Pass::structures, 0, routeBoundary, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"BUAARE", {Pass::structures, color(225, 201, 131), 0, 1, Mark::none, true}},
        {"BUISGL", {Pass::structures, landDetail, landDetail, 1, Mark::structure, true}},
        {"LAKARE", {Pass::structures, inlandWater, shore}},
        {"RIVERS", {Pass::structures, inlandWater, shore}},
        {"CANALS", {Pass::structures, inlandWater, shore}},
        {"DOCARE", {Pass::structures, inlandWater, shore}},
        {"LOKBSN", {Pass::structures, inlandWater, shore}},
        {"ROADWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"RAILWY", {Pass::structures, 0, landDetail, 1, Mark::none, true}},
        {"LNDMRK", {Pass::structures, landDetail, landDetail, 1, Mark::landmark, true}},
        {"OFSPLF", {Pass::structures, 0, shore, 1, Mark::landmark}},
        {"CRANES", {.mark = Mark::structure}},
        {"CTRPNT", {.mark = Mark::structure}},
        {"LNDELV", {.mark = Mark::structure}},
        {"PYLONS", {Pass::structures, dockFill, shore, 1.4F, Mark::structure}},
        {"GRIDRN", {Pass::structures, 0, shore, 1.2F, Mark::structure, false, LinePattern::dashed}},
        {"FNCLNE", {Pass::structures, 0, shore, 1.0F, Mark::none, true}},
        {"RUNWAY", {Pass::structures, 0, landDetail, 1.2F, Mark::structure, true}},
        {"SLOGRD", {Pass::structures, 0, landDetail, 1.0F, Mark::none, true, LinePattern::dashed}},
        {"VEGATN", {Pass::structures, 0, landDetail, 1.0F, Mark::none, true, LinePattern::dotted}},
        {"PRDARE", {.mark = Mark::structure}},
        {"SLOTOP", {Pass::structures, 0, landDetail, 1.2F, Mark::none, true}},
        {"RADSTA", {.mark = Mark::structure}},
        {"RDOSTA", {.mark = Mark::structure}},
        {"CGUSTA", {.mark = Mark::structure}},
        {"RSCSTA", {.mark = Mark::structure}},
        {"SISTAT", {.mark = Mark::structure}},
        {"SISTAW", {.mark = Mark::structure}},
        {"HRBFAC", {.mark = Mark::structure}},
        {"SMCFAC", {.mark = Mark::structure}},
        {"FSHFAC", {Pass::hazards, 0, ink, 1.2F, Mark::sign, false, LinePattern::dashed}},
        {"MARCUL", {Pass::hazards, 0, ink, 1.2F, Mark::sign, false, LinePattern::dashed}},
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
        {"TSEZNE", {Pass::routes, separation, purple}},
        {"TSELNE", {Pass::routes, 0, separation, 4.0F}},
        {"ISTZNE", {Pass::routes, 0, regulation, 1.3F, Mark::none, false, LinePattern::dashed}},
        {"TWRTPT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, false, LinePattern::dashed}},
        {"RCTLPT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, false, LinePattern::dashed}},
        {"RCRTCL", {Pass::routes, 0, shore, 1.2F, Mark::none, false, LinePattern::dashDot}},
        {"RADLNE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"RADRNG", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"RDOCAL", {Pass::routes, 0, regulation, 1.2F, Mark::sign}},
        {"CURENT", {Pass::routes, 0, shore}},
        {"TS_FEB", {.edge = shore}},
        {"DWRTCL", {Pass::routes, 0, shore, 1.2F, Mark::none, false, LinePattern::dashDot}},
        {"DWRTPT", {Pass::routes, 0, routeBoundary, 1.2F, Mark::none, false, LinePattern::dashed}},
        {"RESARE", {Pass::routes, 0, regulation, 1.25F, Mark::sign, true, LinePattern::dashDot}},
        {"ACHARE", {Pass::routes, 0, regulation, 1.25F, Mark::sign, true, LinePattern::dashed}},
        {"CTNARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashed}},
        {"SPLARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"AIRARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashDot}},
        {"DMPGRD", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashed}},
        {"EXEZNE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"PRCARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashed}},
        {"CBLARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashDot}},
        {"CBLOHD", {Pass::routes, 0, regulation, 1.4F, Mark::none, false, LinePattern::dashed}},
        {"CBLSUB", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"PIPARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashDot}},
        {"PIPOHD", {Pass::routes, 0, regulation, 1.4F, Mark::none, false, LinePattern::dashed}},
        {"MIPARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashDot}},
        {"OSPARE", {Pass::routes, 0, regulation, 1.25F, Mark::sign, false, LinePattern::dashed}},
        {"ICNARE", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashed}},
        {"SUBTLN", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dashed}},
        {"CTSARE", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dashed}},
        {"FSHGRD", {Pass::routes, 0, regulation, 1.1F, Mark::sign, true, LinePattern::dotted}},
        {"LOCMAG", {Pass::routes, 0, regulation, 1.1F, Mark::sign, false, LinePattern::dashed}},
        {"ICEARE", {Pass::routes, 0, regulation, 1.25F, Mark::sign, false, LinePattern::dashed}},
        {"PIPSOL", {Pass::routes, 0, regulation, 1.1F, Mark::none, true, LinePattern::dotted}},
        {"LIGHTS", {.mark = Mark::light}},
        {"LITFLT", {.mark = Mark::lightFloat}},
        {"LITVES", {.mark = Mark::lightVessel}},
        {"TOPMAR", {.mark = Mark::topmark}},
        {"DAYMAR", {.mark = Mark::daymark}},
        {"MORFAC", {Pass::structures, 0, shore, 1.4F, Mark::mooring}},
        {"ACHBRT", {Pass::routes, 0, regulation, 1.1F, Mark::anchor, true, LinePattern::dashed}},
        {"BERTHS", {Pass::structures, 0, shore, 1.3F, Mark::berth, true}},
        {"FOGSIG", {.mark = Mark::fogSignal}},
        {"RTPBCN", {.mark = Mark::radarBeacon}},
        {"UWTROC", {Pass::hazards, 0, danger, 1.3F, Mark::rock}},
        {"WATTUR", {Pass::hazards, 0, danger, 1.2F, Mark::sign, false, LinePattern::dotted}},
        {"RAPIDS", {Pass::hazards, 0, danger, 1.4F, Mark::sign}},
        {"WATFAL", {Pass::hazards, 0, danger, 1.4F, Mark::sign}},
        {"SNDWAV", {Pass::hazards, 0, danger, 1.2F, Mark::sign, false, LinePattern::dashed}},
        {"WEDKLP", {Pass::hazards, 0, ink, 1.1F, Mark::sign, true, LinePattern::dotted}},
        {"SPRING", {.mark = Mark::sign}},
        {"LOGPON", {Pass::hazards, 0, danger, 1.3F, Mark::sign, false, LinePattern::dashed}},
        {"OILBAR", {Pass::hazards, 0, danger, 1.8F, Mark::sign, false, LinePattern::dashed}},
        {"FOULAR", {Pass::hazards, 0, danger, 1, Mark::obstruction}},
    };
    if (const auto style = styles.find(name); style != styles.end()) return style->second;
    // Limits of zones and jurisdictions.
    static constexpr std::array<std::string_view, 13> limits{"HRBARE", "FSHZNE", "TESARE", "CONZNE", "COSARE", "CUSZNE", "FRPARE", "ADMARE",
                                       "ARCSLN", "ASLXIS", "STSLNE", "SWPARE", "TIDEWY"};
    if (std::ranges::find(limits, name) == limits.end()) return {};
    return {Pass::routes, 0, routeBoundary, 1.0F, Mark::none, true, LinePattern::dashed};
}

} // namespace

Style styleFor(std::string_view name, const OGRFeature& feature, const PortrayalSettings& settings, double safetyContour) {
    auto style = classStyle(name, feature, settings, safetyContour);
    if (name == "LNDARE" && !style.edge && wkbFlatten(feature.GetGeometryRef()->getGeometryType()) == wkbLineString) {
        style.edge = shore; // A strip of land too narrow for an area.
        style.width = 2.5F;
    }
    if (style.mark != Mark::none) return style;
    if (isPoint(feature)) {
        // Classes that mostly are lines or areas, and have no mark in the middle of one.
        static const std::unordered_map<std::string_view, Mark> points{
            {"LNDARE", Mark::islet}, {"SLCONS", Mark::structure}, {"DAMCON", Mark::structure},
            {"BRIDGE", Mark::structure}, {"PIPSOL", Mark::sign},
        };
        if (const auto mark = points.find(name); mark != points.end()) style.mark = mark->second;
    }
    if (style.mark == Mark::none && enc_codes::fieldIndex(feature, "RESTRN") >= 0) style.mark = Mark::sign;
    return style;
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
