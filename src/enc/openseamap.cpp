/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/openseamap.hpp"
#include "enc/feature_model_codec.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/cache_file.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <ctime>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <ranges>
#include <set>
#include <span>
#include <syncstream>

namespace chart {
namespace {

namespace fs = std::filesystem;
using namespace std::string_view_literals;
using Tags = std::map<std::string, std::string, std::less<>>;
using Codes = std::span<const std::pair<std::string_view, std::int64_t>>;
using OgrFeature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using OgrDataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

constexpr std::string_view waterType = "OpenSeaMapWaterArea";
constexpr std::string_view nameType = "OpenSeaMapGeographicName";
constexpr std::string_view fallbackType = "OpenSeaMapSeamark";
constexpr std::size_t mib = 1024 * 1024;
constexpr std::size_t minimumWorkspace = 32 * mib;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("OpenSeaMap ingestion canceled");
}

std::string_view value(const Tags& tags, std::string_view key) {
    const auto found = tags.find(key);
    return found != tags.end() ? std::string_view(found->second) : std::string_view{};
}

template<typename T>
std::optional<T> number(std::string_view text) {
    if (text.empty()) return {};
    T output{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), output);
    if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && std::isfinite(output)) return output;
    return {};
}

std::optional<double> measure(std::string_view text, std::string_view unit = " m") {
    if (text.ends_with(unit)) text.remove_suffix(unit.size());
    return number<double>(text);
}

// GDAL's HSTORE representation works on both the 3.6 baseline and Trixie.
Tags readTags(std::string_view input) {
    const auto skipSpace = [&] { while (input.starts_with(' ')) input.remove_prefix(1); };
    const auto token = [&]() -> std::string {
        if (!input.starts_with('"')) throw std::runtime_error("Invalid OSM tag output from GDAL");
        input.remove_prefix(1);
        std::string output;
        while (!input.empty()) {
            const auto character = input.front();
            input.remove_prefix(1);
            if (character == '"') return output;
            if (character == '\\' && !input.empty()) {
                output += input.front();
                input.remove_prefix(1);
            } else {
                output += character;
            }
        }
        throw std::runtime_error("Unterminated OSM tag output from GDAL");
    };
    Tags tags;
    while (!input.empty()) {
        skipSpace();
        auto key = token();
        skipSpace();
        if (!input.starts_with("=>")) throw std::runtime_error("Invalid OSM tag separator from GDAL");
        input.remove_prefix(2);
        skipSpace();
        auto tagValue = token();
        tags.emplace(std::move(key), std::move(tagValue));
        skipSpace();
        if (input.empty()) break;
        if (!input.starts_with(',')) throw std::runtime_error("Invalid OSM tag list from GDAL");
        input.remove_prefix(1);
    }
    return tags;
}

struct GeoClass {
    std::string_view type;
    std::string_view label;
    double scale{};
    double waterDistanceM{};
    bool waterContext{};
};

bool explicitlySet(std::string_view tag) {
    return !tag.empty() && tag != "no" && tag != "false" && tag != "0";
}

std::optional<GeoClass> geography(const Tags& tags, int dimension) {
    const auto natural = value(tags, "natural");
    const auto landuse = value(tags, "landuse");
    const auto water = value(tags, "water");
    const auto waterway = value(tags, "waterway");
    const auto manMade = value(tags, "man_made");
    const auto place = value(tags, "place");
    const auto named = !value(tags, "name").empty() || !value(tags, "name:en").empty();
    if (natural == "coastline" && dimension == 1) return GeoClass{"Coastline", "coastline", 0, 0, true};
    if ((place == "island" || place == "islet") && dimension == 2) return GeoClass{"LandArea", "island", 250000};
    if (waterway == "lock_gate") return GeoClass{"Gate", "lock"};
    if (explicitlySet(value(tags, "lock")) && waterway == "canal") {
        return GeoClass{dimension == 2 ? "LockBasin" : "Canal", "lock", 25000, 0, true};
    }
    if (waterway == "dock" && dimension == 2) return GeoClass{"DockArea", "dock", 35000, 0, true};
    if (dimension == 2 && (natural == "water" || natural == "bay" || natural == "strait" ||
                           landuse == "reservoir" || waterway == "riverbank")) {
        if (water == "river" || waterway == "riverbank") return GeoClass{"River", "river", 175000, 0, true};
        if (water == "canal") return GeoClass{"Canal", "canal", 100000, 0, true};
        if (water == "lake" || water == "reservoir" || landuse == "reservoir") {
            return GeoClass{"Lake", "lake", 250000, 0, true};
        }
        if (water == "wastewater" || water == "sewage" || water == "basin" || water == "fishpond" ||
            water == "reflecting_pool" || water == "swimming_pool") return {};
        return GeoClass{waterType, "water", 300000, 0, water != "pond"};
    }
    if (dimension == 1 && (waterway == "river" || waterway == "canal" || waterway == "tidal_channel")) {
        return GeoClass{waterway == "river" ? "River" : "Canal", "waterway", 175000, 0, true};
    }
    if (manMade == "lighthouse" || value(tags, "building") == "lighthouse") return GeoClass{"Landmark", "lighthouse", 300000};
    if (manMade == "pier" || manMade == "breakwater" || manMade == "groyne" || manMade == "quay") {
        return GeoClass{"ShorelineConstruction", manMade, 45000};
    }
    if (manMade == "harbour" || explicitlySet(value(tags, "harbour"))) return GeoClass{"HarbourFacility", "harbour", 180000};
    if (value(tags, "leisure") == "marina") return GeoClass{"SmallCraftFacility", "marina", 80000};
    if (manMade == "bridge" || value(tags, "bridge") == "movable" ||
        (dimension == 1 && explicitlySet(value(tags, "bridge")))) {
        return GeoClass{value(tags, "bridge") == "movable" ? "SpanOpening" : "Bridge", "bridge", 40000, -1};
    }
    if (!named) return {};
    if (place == "sea" || place == "ocean" || natural == "bay" || natural == "strait" || natural == "cape" ||
        place == "island" || place == "islet") {
        return GeoClass{nameType, "geographic-name", place == "sea" || place == "ocean" ? 3500000. : 300000.};
    }
    if (dimension != 0) return {};
    if (place == "city") return GeoClass{nameType, "city", 750000, 12000};
    if (place == "town") return GeoClass{nameType, "town", 350000, 6000};
    if (place == "village" || place == "suburb") return GeoClass{nameType, place, 130000, 2200};
    if (place == "hamlet") return GeoClass{nameType, "hamlet", 50000, 900};
    if (natural == "peak" && measure(value(tags, "ele")).value_or(0) >= 300) {
        return GeoClass{nameType, "peak", 220000, 8000};
    }
    return {};
}

constexpr std::pair<std::string_view, std::string_view> seamarkTypes[]{
    {"buoy_lateral", "LateralBuoy"}, {"buoy_cardinal", "CardinalBuoy"},
    {"buoy_isolated_danger", "IsolatedDangerBuoy"}, {"buoy_safe_water", "SafeWaterBuoy"},
    {"buoy_special_purpose", "SpecialPurposeGeneralBuoy"}, {"buoy_installation", "InstallationBuoy"},
    {"buoy_emergency_wreck_marking", "EmergencyWreckMarkingBuoy"},
    {"beacon_lateral", "LateralBeacon"}, {"beacon_cardinal", "CardinalBeacon"},
    {"beacon_isolated_danger", "IsolatedDangerBeacon"}, {"beacon_safe_water", "SafeWaterBeacon"},
    {"beacon_special_purpose", "SpecialPurposeGeneralBeacon"}, {"mooring", "MooringBuoy"},
    {"light_float", "LightFloat"}, {"light_vessel", "LightVessel"},
    {"anchorage", "AnchorageArea"}, {"anchor_berth", "AnchorBerth"},
    {"harbour", "HarbourFacility"}, {"harbour_basin", "DockArea"}, {"harbour_facility", "HarbourFacility"},
    {"small_craft_facility", "SmallCraftFacility"}, {"berth", "Berth"},
    {"bridge", "Bridge"}, {"lock_basin", "LockBasin"}, {"gate", "Gate"},
    {"shoreline_construction", "ShorelineConstruction"}, {"landmark", "Landmark"},
    {"wreck", "Wreck"}, {"rock", "UnderwaterAwashRock"}, {"obstruction", "Obstruction"},
    {"pile", "Pile"}, {"distance_mark", "DistanceMark"}, {"daymark", "Daymark"},
    {"fog_signal", "FogSignal"}, {"radar_transponder", "RadarTransponderBeacon"},
    {"pilot_boarding", "PilotBoardingPlace"}, {"signal_station_traffic", "SignalStationTraffic"},
    {"signal_station_warning", "SignalStationWarning"}, {"fairway", "Fairway"},
};

std::string_view seamarkType(std::string_view mark) {
    const auto found = std::ranges::find(seamarkTypes, mark, &std::pair<std::string_view, std::string_view>::first);
    return found != std::end(seamarkTypes) ? found->second : fallbackType;
}

bool explicitLight(std::string_view seamark) {
    return seamark == "light_major" || seamark == "light_minor" || seamark == "light";
}

bool knownFallbackMark(std::string_view mark) {
    constexpr std::string_view marks[]{"notice", "notice_mark", "navigation_area", "restricted_area",
        "separation_boundary", "separation_lane", "separation_line", "separation_zone", "warning",
        "waterway", "waterway_axis", "seabed_area", "rapids", "weed", "ferry_route", "calling-in_point",
        "shoreline", "tide_gauge", "crane", "radio_station", "rescue_station", "offshore_platform",
        "dolphin", "bollard", "distance_mark", "water_turbulence", "buoy_special", "beacon_special"};
    return std::ranges::find(marks, mark) != std::end(marks);
}

bool permitSeamark(std::string_view key, std::string_view mark) {
    if (key == "type" || key == "name" || key == "ref" || key == "reference") return true;
    const auto typeEnd = key.find(':');
    if (typeEnd == std::string_view::npos) return false;
    const auto group = key.substr(0, typeEnd);
    auto attribute = key.substr(typeEnd + 1);
    if (group != mark && group != "light" && group != "light_major" && group != "light_minor" &&
        group != "topmark" && group != "daymark" && group != "notice" && group != "fog_signal" &&
        group != "radar_transponder" && seamarkType(group) == fallbackType && !knownFallbackMark(group)) return false;
    if (const auto separator = attribute.find(':'); separator != std::string_view::npos) {
        const auto index = number<unsigned>(attribute.substr(0, separator));
        if (!index || *index == 0) return false;
        attribute.remove_prefix(separator + 1);
    }
    constexpr std::string_view attributes[]{"shape", "colour", "colour_pattern", "category", "system", "name", "ref", "reference",
        "character", "exhibition", "group", "height", "multiple", "orientation", "orient", "period", "range",
        "sector_start", "sector_end", "sequence", "visibility", "status", "reflectivity", "conspicuity",
        "construction", "depth", "depth_minimum", "depth_maximum", "water_level", "clearance_height", "clearance_width",
        "clearance_height_closed", "clearance_height_open", "clearance_height_safe", "clearance_width_open",
        "function", "surface", "restriction", "bank", "impact", "addition", "direction", "channel",
        "frequency", "signal_group", "signal_period", "clearance", "diameter", "width", "length", "seabed",
        "minimum_depth", "maximum_depth", "vertical_clearance", "horizontal_clearance", "distance", "accuracy"};
    return std::ranges::find(attributes, attribute) != std::end(attributes);
}

std::vector<FeatureAttribute> filtered(const Tags& tags, const GeoClass& kind, std::string_view mark,
                                       std::size_t& countDiscarded) {
    const auto mixedBridge = kind.label == "bridge" && (!value(tags, "highway").empty() || !value(tags, "railway").empty());
    const auto hasGenericBusiness = !value(tags, "shop").empty() || !value(tags, "office").empty() ||
        (!value(tags, "amenity").empty() && value(tags, "amenity") != "ferry_terminal");
    std::vector<FeatureAttribute> accepted;
    for (const auto& [tag, text] : tags) {
        const std::string_view key(tag);
        bool allowed{};
        if (key.starts_with("seamark:")) allowed = permitSeamark(key.substr(8), mark) && (key != "seamark:type" || !mark.empty());
        if (key == "name" || key == "name:en") {
            allowed = !mixedBridge && !hasGenericBusiness && value(tags, "highway").empty() && value(tags, "railway").empty();
        }
        if (key == "natural") {
            constexpr std::string_view natural[]{"coastline", "water", "bay", "strait", "cape", "peak"};
            allowed = std::ranges::find(natural, text) != std::end(natural);
        }
        if (key == "place") {
            constexpr std::string_view places[]{"island", "islet", "sea", "ocean", "city", "town", "village", "suburb", "hamlet"};
            allowed = std::ranges::find(places, text) != std::end(places) && (kind.type == nameType || kind.label == "island");
        }
        if (key == "waterway") {
            constexpr std::string_view ways[]{"canal", "river", "riverbank", "tidal_channel", "dock", "lock_gate"};
            allowed = std::ranges::find(ways, text) != std::end(ways);
        }
        if (key == "water") {
            constexpr std::string_view waters[]{"lake", "river", "canal", "reservoir", "pond", "lagoon", "oxbow", "stream_pool", "moat"};
            allowed = std::ranges::find(waters, text) != std::end(waters);
        }
        if (key == "man_made") {
            constexpr std::string_view structures[]{"pier", "breakwater", "groyne", "quay", "lighthouse", "harbour", "bridge"};
            allowed = std::ranges::find(structures, text) != std::end(structures);
        }
        if (key == "landuse") allowed = text == "reservoir";
        if (key == "leisure") allowed = text == "marina";
        if (key == "harbour") {
            constexpr std::string_view harbours[]{"yes", "ferry", "fishing", "marina", "naval", "container", "industrial"};
            allowed = std::ranges::find(harbours, text) != std::end(harbours);
        }
        if (key == "lock" || key == "boat" || key == "ship" || key == "tidal") {
            allowed = text == "yes" || text == "no" || text == "designated" || text == "permissive";
        }
        if (key == "ele") allowed = kind.label == "peak" && measure(text).has_value();
        if (key == "depth" || key == "maxdraught") allowed = measure(text).has_value();
        if (kind.label == "bridge") {
            if (key == "bridge:name") allowed = true;
            if (key == "bridge") allowed = text == "yes" || text == "movable" || text == "viaduct" || text == "suspension";
            if (key == "bridge:movable") {
                constexpr std::string_view openings[]{"bascule", "drawbridge", "lift", "swing", "retractable", "submersible", "yes"};
                allowed = std::ranges::find(openings, text) != std::end(openings);
            }
        }
        if (allowed && !text.empty() && text.size() <= 4096) accepted.push_back({tag, text});
        else ++countDiscarded;
    }
    return accepted;
}

std::string_view tag(const ChartFeature& record, std::string_view key) {
    if (const auto* field = featureAttribute(record.sourceAttributes, key)) {
        if (const auto* text = std::get_if<std::string>(field)) return *text;
    }
    return {};
}

void textAttribute(ChartFeature& record, std::string_view name, std::string_view source) {
    if (!source.empty()) record.attributes.push_back({std::string(name), std::string(source)});
}

void decimalAttribute(ChartFeature& record, std::string_view name, std::string_view source, std::string_view unit = " m",
                      double maximum = 20000) {
    if (const auto numeric = measure(source, unit); numeric && *numeric >= 0 && *numeric <= maximum) {
        record.attributes.push_back({std::string(name), *numeric});
    }
}

void codedAttribute(ChartFeature& record, std::string_view name, std::string_view source, Codes codes, bool list = false) {
    if (source.empty()) return;
    std::vector<std::int64_t> values;
    for (const auto part : source | std::views::split(';')) {
        auto item = std::string_view(part.begin(), part.end());
        while (item.starts_with(' ')) item.remove_prefix(1);
        while (item.ends_with(' ')) item.remove_suffix(1);
        const auto mapped = std::ranges::find(codes, item, &std::pair<std::string_view, std::int64_t>::first);
        if (mapped == codes.end()) return;
        values.push_back(mapped->second);
    }
    if (list) record.attributes.push_back({std::string(name), std::move(values)});
    else if (values.size() == 1) record.attributes.push_back({std::string(name), values.front()});
}

constexpr std::pair<std::string_view, std::int64_t> colours[]{
    {"white", 1}, {"black", 2}, {"red", 3}, {"green", 4}, {"blue", 5}, {"yellow", 6},
    {"grey", 7}, {"gray", 7}, {"brown", 8}, {"amber", 9}, {"violet", 10},
    {"orange", 11}, {"magenta", 12}, {"pink", 13},
};
constexpr std::pair<std::string_view, std::int64_t> patterns[]{
    {"horizontal", 1}, {"vertical", 2}, {"diagonal", 3}, {"squared", 4}, {"stripes", 5}, {"border", 6},
};
constexpr std::pair<std::string_view, std::int64_t> buoyShapes[]{
    {"conical", 1}, {"can", 2}, {"cylindrical", 2}, {"spherical", 3}, {"pillar", 4}, {"spar", 5},
    {"barrel", 6}, {"super-buoy", 7}, {"super_buoy", 7}, {"ice_buoy", 8},
};
constexpr std::pair<std::string_view, std::int64_t> beaconShapes[]{
    {"stake", 1}, {"pole", 1}, {"perch", 1}, {"post", 1}, {"whity", 2}, {"tower", 3},
    {"lattice", 4}, {"pile", 5}, {"cairn", 6}, {"buoyant", 7},
};
constexpr std::pair<std::string_view, std::int64_t> lateral[]{
    {"port", 1}, {"starboard", 2}, {"preferred_channel_starboard", 3}, {"preferred_channel_port", 4},
    {"preferred_channel_to_starboard", 3}, {"preferred_channel_to_port", 4},
};
constexpr std::pair<std::string_view, std::int64_t> cardinal[]{
    {"north", 1}, {"east", 2}, {"south", 3}, {"west", 4},
};
constexpr std::pair<std::string_view, std::int64_t> topmarkShapes[]{
    {"cone, point up", 1}, {"cone, point down", 2}, {"sphere", 3}, {"2 spheres", 4}, {"2 sphere", 4},
    {"cylinder", 5}, {"board", 6}, {"x-shape", 7}, {"cross", 8}, {"cube, point up", 9},
    {"2 cones, point to point", 10}, {"2 cones, base to base", 11}, {"rhombus", 12},
    {"2 cones, points up", 13}, {"2 cones, points down", 14}, {"besom, point up", 15},
    {"2 cones point together", 10}, {"2 cones base together", 11}, {"2 cones point up", 13}, {"2 cones point down", 14},
    {"besom, point down", 16}, {"flag", 17}, {"sphere over rhombus", 18}, {"square", 19},
    {"rectangle, horizontal", 20}, {"rectangle, vertical", 21}, {"trapezium, up", 22},
    {"trapezium, down", 23}, {"triangle, point up", 24}, {"triangle, point down", 25}, {"circle", 26},
};
constexpr std::pair<std::string_view, std::int64_t> lightCharacters[]{
    {"F", 1}, {"Fl", 2}, {"LFl", 3}, {"Q", 4}, {"VQ", 5}, {"UQ", 6}, {"Iso", 7}, {"Oc", 8},
    {"IQ", 9}, {"IVQ", 10}, {"IUQ", 11}, {"Mo", 12}, {"F.Fl", 13}, {"Fl.LFl", 14},
    {"Oc.Fl", 15}, {"F.LFl", 16}, {"Al.Oc", 17}, {"Al.LFl", 18}, {"Al.Fl", 19},
    {"Al.Gr", 20}, {"Q+LFl", 25}, {"VQ+LFl", 26}, {"UQ+LFl", 27}, {"Al", 28}, {"F.Al.Fl", 29},
};
constexpr std::pair<std::string_view, std::int64_t> lightCategories[]{
    {"directional", 1}, {"leading", 4}, {"aero", 5}, {"air_obstruction", 6}, {"fog_detector", 7},
    {"floodlight", 8}, {"strip_light", 9}, {"subsidiary", 10}, {"spotlight", 11}, {"front", 12},
    {"rear", 13}, {"lower", 14}, {"upper", 15}, {"moire", 16}, {"emergency", 17}, {"bearing", 18},
    {"horizontal", 19}, {"vertical", 20},
};
constexpr std::pair<std::string_view, std::int64_t> lightVisibility[]{
    {"high", 1}, {"low", 2}, {"faint", 3}, {"intensified", 4}, {"unintensified", 5},
    {"restricted", 6}, {"obscured", 7}, {"partially_obscured", 8},
};
constexpr std::pair<std::string_view, std::int64_t> specialPurposes[]{
    {"firing_danger_area", 1}, {"target", 2}, {"marker_ship", 3}, {"degaussing_range", 4}, {"barge", 5},
    {"cable", 6}, {"spoil_ground", 7}, {"outfall", 8}, {"odas", 9}, {"recording", 10}, {"seaplane_anchorage", 11},
    {"recreation_zone", 12}, {"private", 13}, {"mooring", 14}, {"lanby", 15}, {"leading", 16}, {"measured_distance", 17},
    {"notice", 18}, {"tss", 19}, {"no_anchoring", 20}, {"pipeline", 39}, {"anchorage", 40}, {"diving", 43},
    {"foul_ground", 45}, {"yachting", 46}, {"work_in_progress", 51},
};

void normalize(ChartFeature& record, const GeoClass& kind, std::string_view mark) {
    const auto prefix = "seamark:" + std::string(mark) + ":";
    auto name = tag(record, "seamark:name");
    if (name.empty() && !mark.empty()) name = tag(record, prefix + "name");
    if (name.empty() && kind.label == "bridge") name = tag(record, "bridge:name");
    if (name.empty()) name = tag(record, "name");
    auto identifier = tag(record, "seamark:ref");
    if (identifier.empty() && !mark.empty()) identifier = tag(record, prefix + "ref");
    if (identifier.empty()) identifier = tag(record, "seamark:reference");
    if (identifier.empty() && !mark.empty()) identifier = tag(record, prefix + "reference");
    if (name.empty()) name = identifier;
    textAttribute(record, "featureName.name", name);
    const auto translated = tag(record, "name:en");
    if (!translated.empty() && translated != name) textAttribute(record, "featureName.name[1]", translated);
    textAttribute(record, "navigationIdentifier", identifier);
    if (kind.label == "bridge") {
        constexpr std::pair<std::string_view, std::int64_t> bridgeCategories[]{
            {"fixed", 1}, {"opening", 2}, {"movable", 2}, {"swing", 3}, {"lifting", 4}, {"lift", 4},
            {"bascule", 5}, {"pontoon", 6}, {"drawbridge", 7}, {"draw", 7}, {"transporter", 8},
            {"footbridge", 9}, {"viaduct", 10}, {"aqueduct", 11}, {"suspension", 12},
        };
        auto category = tag(record, "seamark:bridge:category");
        if (category.empty()) category = tag(record, "bridge:movable");
        if (category.empty()) category = tag(record, "bridge");
        codedAttribute(record, "categoryOfBridge", category, bridgeCategories, true);
        decimalAttribute(record, "horizontalClearanceFixed.horizontalClearanceValue", tag(record, "seamark:bridge:clearance_width"));
        decimalAttribute(record, "verticalClearanceFixed.verticalClearanceValue", tag(record, "seamark:bridge:clearance_height"));
        decimalAttribute(record, "verticalClearanceOpen.verticalClearanceValue", tag(record, "seamark:bridge:clearance_height_open"));
        decimalAttribute(record, "verticalClearanceClosed.verticalClearanceValue", tag(record, "seamark:bridge:clearance_height_closed"));
        decimalAttribute(record, "verticalClearanceSafe.verticalClearanceValue", tag(record, "seamark:bridge:clearance_height_safe"));
    }
    if (kind.label == "peak") decimalAttribute(record, "elevation", tag(record, "ele"));
    if (kind.label == "lighthouse") record.attributes.push_back({"categoryOfLandmark", std::vector<std::int64_t>{17}});
    if (kind.label == "lock" && kind.type == "Gate") record.attributes.push_back({"categoryOfGate", std::int64_t{4}});
    if (kind.type == "ShorelineConstruction") {
        constexpr std::pair<std::string_view, std::int64_t> constructions[]{
            {"breakwater", 1}, {"groyne", 2}, {"mole", 3}, {"pier", 4}, {"jetty", 4}, {"promenade_pier", 5},
            {"wharf", 6}, {"quay", 6}, {"training_wall", 7}, {"rip_rap", 8}, {"revetment", 9},
            {"seawall", 10}, {"sea_wall", 10}, {"landing_steps", 11}, {"ramp", 12}, {"slipway", 13},
        };
        auto category = tag(record, "seamark:shoreline_construction:category");
        if (category.empty()) category = kind.label;
        codedAttribute(record, "categoryOfShorelineConstruction", category, constructions);
    }
    if (mark.empty()) return;
    codedAttribute(record, "colour", tag(record, prefix + "colour"), colours, true);
    codedAttribute(record, "colourPattern", tag(record, prefix + "colour_pattern"), patterns, true);
    if (mark.starts_with("buoy_")) codedAttribute(record, "buoyShape", tag(record, prefix + "shape"), buoyShapes);
    if (mark.starts_with("beacon_")) codedAttribute(record, "beaconShape", tag(record, prefix + "shape"), beaconShapes);
    if (mark.ends_with("_lateral")) codedAttribute(record, "categoryOfLateralMark", tag(record, prefix + "category"), lateral);
    if (mark.ends_with("_cardinal")) codedAttribute(record, "categoryOfCardinalMark", tag(record, prefix + "category"), cardinal);
    if (mark.ends_with("_special_purpose") || mark == "daymark") {
        codedAttribute(record, "categoryOfSpecialPurposeMark", tag(record, prefix + "category"), specialPurposes, true);
    }
    if (mark == "distance_mark") {
        constexpr std::pair<std::string_view, std::int64_t> distanceCategories[]{
            {"not_installed", 1}, {"pole", 2}, {"board", 3}, {"unknown", 4},
        };
        codedAttribute(record, "categoryOfDistanceMark", tag(record, prefix + "category"), distanceCategories);
        decimalAttribute(record, "waterwayDistance", tag(record, prefix + "distance"), " km");
    }
    if (mark == "mooring") {
        constexpr std::pair<std::string_view, std::int64_t> mooringCategories[]{
            {"dolphin", 1}, {"deviation_dolphin", 2}, {"bollard", 3}, {"tie-up_wall", 4},
            {"post", 5}, {"pile", 5}, {"chain", 6}, {"wire", 6}, {"cable", 6}, {"buoy", 7},
        };
        codedAttribute(record, "categoryOfMooringWarpingFacility", tag(record, prefix + "category"), mooringCategories);
    }
    if (mark == "landmark") {
        constexpr std::pair<std::string_view, std::int64_t> landmarks[]{
            {"cairn", 1}, {"chimney", 3}, {"dish_aerial", 4}, {"flagstaff", 5}, {"mast", 7}, {"monument", 9},
            {"column", 10}, {"obelisk", 12}, {"statue", 13}, {"cross", 14}, {"dome", 15}, {"radar_scanner", 16},
            {"tower", 17}, {"windmill", 18}, {"windmotor", 19}, {"spire", 20}, {"minaret", 20},
        };
        constexpr std::pair<std::string_view, std::int64_t> prominence[]{{"conspicuous", 1}, {"not_conspicuous", 2}};
        codedAttribute(record, "categoryOfLandmark", tag(record, prefix + "category"), landmarks, true);
        codedAttribute(record, "visualProminence", tag(record, prefix + "conspicuity"), prominence);
    }
    constexpr std::pair<std::string_view, std::int64_t> systems[]{{"iala-a", 1}, {"iala-b", 2}};
    codedAttribute(record, "marksNavigationalSystemOf", tag(record, prefix + "system"), systems);
}

std::unique_ptr<OGRGeometry> readGeometry(std::span<const std::uint8_t> bytes) {
    OGRGeometry* geometry{};
    if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &geometry, bytes.size(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot read staged OpenSeaMap geometry");
    }
    return std::unique_ptr<OGRGeometry>(geometry);
}

void geometryOf(ChartFeature& record, const OGRGeometry& geometry, std::size_t workingBytes) {
    const auto bytes = geometry.WkbSize();
    // The input, normalized model, spool and index can each hold a copy of a record.
    if (bytes > workingBytes / 8) throw ResourcePressure("An OpenSeaMap geometry exceeds the ingestion memory budget");
    record.geometry.resize(bytes);
    if (geometry.exportToWkb(wkbNDR, record.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot export OpenSeaMap geometry for " + record.sourceId);
    }
    OGREnvelope extent{};
    geometry.getEnvelope(&extent);
    if (!std::isfinite(extent.MinX) || !std::isfinite(extent.MinY) || !std::isfinite(extent.MaxX) || !std::isfinite(extent.MaxY) ||
        extent.MinX < -180 || extent.MaxX > 180 || extent.MinY < -90 || extent.MaxY > 90) {
        throw std::runtime_error("Invalid OpenSeaMap WGS 84 geometry for " + record.sourceId);
    }
    record.bounds = FeatureBounds{extent.MinX, extent.MinY, extent.MaxX, extent.MaxY};
}

std::unique_ptr<OGRPoint> objectPoint(const OGRGeometry& geometry) {
    auto point = std::make_unique<OGRPoint>();
    if (wkbFlatten(geometry.getGeometryType()) == wkbPoint) {
        *point = *geometry.toPoint();
    } else if (geometry.Centroid(point.get()) != OGRERR_NONE || point->IsEmpty()) {
        return {};
    }
    return point;
}

std::string_view lightTag(const ChartFeature& parent, std::string_view number, std::string_view attribute) {
    const auto prefix = number.empty() ? std::string("seamark:light:") : "seamark:light:" + std::string(number) + ":";
    auto text = tag(parent, prefix + std::string(attribute));
    if (text.empty() && number.empty()) {
        const auto type = tag(parent, "seamark:type");
        if (explicitLight(type) && type != "light") {
            text = tag(parent, "seamark:" + std::string(type) + ":" + std::string(attribute));
        }
    }
    return text;
}

void lightAttributes(ChartFeature& light, const ChartFeature& parent, std::string_view index, std::string_view mark) {
    const auto field = [&](std::string_view name) { return lightTag(parent, index, name); };
    const auto start = number<double>(field("sector_start"));
    const auto end = number<double>(field("sector_end"));
    auto direction = field("orientation");
    if (direction.empty()) direction = field("orient");
    const auto bearing = measure(direction, "°");
    const auto sector = start && end && *start >= 0 && *start <= 360 && *end >= 0 && *end <= 360;
    const auto directional = bearing && *bearing >= 0 && *bearing <= 360 && field("category") == "directional";
    const auto hasSectorAttribute = !field("sector_start").empty() || !field("sector_end").empty();
    if (sector || directional) light.type = "LightSectored";
    else if (hasSectorAttribute || field("category") == "directional") light.type = fallbackType;
    else light.type = "LightAllAround";
    if (mark == "light_major" || mark == "light_minor") {
        light.attributes.push_back({"openSeaMapMajorLight", mark == "light_major"});
    }
    codedAttribute(light, "colour", field("colour"), colours, true);
    codedAttribute(light, "categoryOfLight", field("category"), lightCategories, true);
    codedAttribute(light, "lightVisibility", field("visibility"), lightVisibility, true);
    codedAttribute(light, "rhythmOfLight.lightCharacteristic", field("character"), lightCharacters);
    decimalAttribute(light, "rhythmOfLight.signalPeriod", field("period"), " s");
    auto range = field("range");
    if (range.ends_with(" M")) range.remove_suffix(2);
    decimalAttribute(light, "valueOfNominalRange", range, " NM");
    decimalAttribute(light, "height", field("height"));
    decimalAttribute(light, "orientationValue", direction, "°", 360);
    textAttribute(light, "rhythmOfLight.signalGroup", field("group"));
    textAttribute(light, "rhythmOfLight.sequence", field("sequence"));
    auto identifier = field("reference");
    if (identifier.empty()) identifier = field("ref");
    textAttribute(light, "navigationIdentifier", identifier);
    if (sector) {
        light.attributes.push_back({"sectorLimit.sectorLimitOne", *start});
        light.attributes.push_back({"sectorLimit.sectorLimitTwo", *end});
    }
}

std::set<unsigned> lightIndices(const ChartFeature& record) {
    std::set<unsigned> indices;
    constexpr std::string_view lightPrefix = "seamark:light:";
    for (const auto& attribute : record.sourceAttributes) {
        auto code = std::string_view(attribute.code);
        if (!code.starts_with(lightPrefix)) continue;
        code.remove_prefix(lightPrefix.size());
        const auto split = code.find(':');
        if (split == std::string_view::npos) indices.insert(0);
        else if (const auto index = number<unsigned>(code.substr(0, split))) indices.insert(*index);
    }
    return indices;
}

void publishObject(ChartFeature& parent, const OGRGeometry& geometry, const GeoClass& kind,
                   std::string_view mark, std::size_t workingBytes, const ChartRecordConsumer& consume) {
    auto lights = lightIndices(parent);
    if (explicitLight(mark) && lights.empty()) lights.insert(0);
    if (explicitLight(mark) && lights.contains(0)) {
        lightAttributes(parent, parent, {}, mark);
        lights.erase(0);
    } else if (explicitLight(mark)) {
        // Keep one stable, inspectable station for its numbered component links.
        parent.type = "OpenSeaMapLightStation";
    }
    const auto topmark = !tag(parent, "seamark:topmark:shape").empty();
    const auto point = lights.empty() && !topmark ? nullptr : objectPoint(geometry);
    if (point) {
        for (const auto index : lights) {
            const auto suffix = std::to_string(index);
            ChartFeature light;
            light.sourceId = parent.sourceId + ":light:" + suffix;
            light.sourceType = "seamark:light";
            light.conversion = parent.conversion;
            const auto rawNumber = index == 0 ? std::string{} : suffix;
            lightAttributes(light, parent, rawNumber, mark);
            const auto prefix = rawNumber.empty() ? std::string("seamark:light:") : "seamark:light:" + rawNumber + ":";
            for (const auto& attribute : parent.sourceAttributes) {
                if (!attribute.code.starts_with(prefix)) continue;
                if (rawNumber.empty() && std::string_view(attribute.code).substr(prefix.size()).find(':') != std::string_view::npos) continue;
                light.sourceAttributes.push_back(attribute);
            }
            light.links.push_back({RecordKind::feature, parent.sourceType, parent.sourceId, "OpenSeaMapComponent", "parent"});
            parent.links.push_back({RecordKind::feature, light.sourceType, light.sourceId, "OpenSeaMapComponent", "light"});
            geometryOf(light, *point, workingBytes);
            consume(light);
        }
        if (topmark) {
            ChartFeature component;
            component.sourceId = parent.sourceId + ":topmark";
            component.sourceType = "seamark:topmark";
            component.type = "Topmark";
            component.conversion = parent.conversion;
            codedAttribute(component, "topmarkDaymarkShape", tag(parent, "seamark:topmark:shape"), topmarkShapes);
            codedAttribute(component, "colour", tag(parent, "seamark:topmark:colour"), colours, true);
            codedAttribute(component, "colourPattern", tag(parent, "seamark:topmark:colour_pattern"), patterns, true);
            for (const auto& attribute : parent.sourceAttributes) {
                if (attribute.code.starts_with("seamark:topmark:")) component.sourceAttributes.push_back(attribute);
            }
            component.links.push_back({RecordKind::feature, parent.sourceType, parent.sourceId, "OpenSeaMapComponent", "parent"});
            parent.links.push_back({RecordKind::feature, component.sourceType, component.sourceId, "OpenSeaMapComponent", "topmark"});
            geometryOf(component, *point, workingBytes);
            consume(component);
        }
    }
    if (kind.type == nameType && geometry.getDimension() > 0) {
        if (const auto location = objectPoint(geometry)) geometryOf(parent, *location, workingBytes);
    }
    consume(parent);
}

void sqliteCheck(sqlite3* database, int result) {
    if (result != SQLITE_OK) throw std::runtime_error("OpenSeaMap staging: " + std::string(sqlite3_errmsg(database)));
}

class Statement {
public:
    Statement(sqlite3* database, const char* sql) : database_(database) {
        sqliteCheck(database_, sqlite3_prepare_v2(database_, sql, -1, &statement_, nullptr));
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    void text(int field, const std::string& value) {
        sqliteCheck(database_, sqlite3_bind_text64(statement_, field, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void real(int field, double value) { sqliteCheck(database_, sqlite3_bind_double(statement_, field, value)); }
    void bytes(int field, std::span<const std::uint8_t> payload) {
        sqliteCheck(database_, sqlite3_bind_blob64(statement_, field, payload.data(), payload.size(), SQLITE_TRANSIENT));
    }
    bool row() {
        const auto result = sqlite3_step(statement_);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) sqliteCheck(database_, result);
        return false;
    }
    void reset() { sqliteCheck(database_, sqlite3_reset(statement_)); }
    void execute() { static_cast<void>(row()); reset(); }
    std::string text(int field) const {
        return reinterpret_cast<const char*>(sqlite3_column_text(statement_, field));
    }
    double real(int field) const { return sqlite3_column_double(statement_, field); }
    std::span<const std::uint8_t> bytes(int field) const {
        return {static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, field)),
                static_cast<std::size_t>(sqlite3_column_bytes(statement_, field))};
    }

private:
    sqlite3* database_;
    sqlite3_stmt* statement_{};
};

class WaterContext {
public:
    explicit WaterContext(const fs::path& workspace) : file_(workspace / "water-context.sqlite") {
        sqlite3* database{};
        const auto result = sqlite3_open_v2(file_.path().c_str(), &database, SQLITE_OPEN_READWRITE, nullptr);
        database_.reset(database);
        if (!database) throw std::runtime_error("Cannot open OpenSeaMap staging database");
        sqliteCheck(database, result);
        sql("PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; PRAGMA cache_size=-2048; PRAGMA temp_store=FILE;"
            "CREATE TABLE water(id INTEGER PRIMARY KEY, geom BLOB NOT NULL);"
            "CREATE VIRTUAL TABLE water_extent USING rtree(id,min_x,max_x,min_y,max_y);"
            "CREATE TABLE pending(id TEXT PRIMARY KEY, source_type TEXT NOT NULL, type TEXT NOT NULL,"
            " class TEXT NOT NULL, distance REAL NOT NULL, model BLOB NOT NULL, geom BLOB NOT NULL); BEGIN;");
        storeWater_ = std::make_unique<Statement>(database, "INSERT INTO water(geom) VALUES(?1)");
        storeExtent_ = std::make_unique<Statement>(database,
            "INSERT INTO water_extent VALUES(last_insert_rowid(),?1,?2,?3,?4)");
        storePending_ = std::make_unique<Statement>(database, "INSERT OR IGNORE INTO pending VALUES(?1,?2,?3,?4,?5,?6,?7)");
        fetchWater_ = std::make_unique<Statement>(database,
            "SELECT geom FROM water_extent e JOIN water USING(id)"
            " WHERE e.max_x>=?1 AND e.min_x<=?2 AND e.max_y>=?3 AND e.min_y<=?4");
    }

    void water(const ChartFeature& record) {
        storeWater_->bytes(1, record.geometry);
        storeWater_->execute();
        const auto& extent = *record.bounds;
        storeExtent_->real(1, extent.minX);
        storeExtent_->real(2, extent.maxX);
        storeExtent_->real(3, extent.minY);
        storeExtent_->real(4, extent.maxY);
        storeExtent_->execute();
    }

    void pending(const ChartFeature& record, const GeoClass& kind) {
        storePending_->text(1, record.sourceId);
        storePending_->text(2, record.sourceType);
        storePending_->text(3, record.type);
        storePending_->text(4, std::string(kind.label));
        storePending_->real(5, kind.waterDistanceM);
        storePending_->bytes(6, feature_model_codec::encode(record));
        storePending_->bytes(7, record.geometry);
        storePending_->execute();
    }

    void ready() { sql("COMMIT"); }

    void visit(const std::function<void(ChartFeature&, const OGRGeometry&, const GeoClass&, bool)>& use,
               std::stop_token stop) {
        Statement rows(database_.get(), "SELECT * FROM pending ORDER BY rowid");
        while (rows.row()) {
            checkStop(stop);
            ChartFeature record;
            record.sourceId = rows.text(0);
            record.sourceType = rows.text(1);
            record.type = rows.text(2);
            record.conversion = "OpenSeaMap community feature";
            const auto label = rows.text(3);
            const auto distance = rows.real(4);
            feature_model_codec::ModelReader reader(rows.bytes(5));
            feature_model_codec::readFeatureModel(reader, record);
            reader.finish();
            const auto geometry = rows.bytes(6);
            record.geometry.assign(geometry.begin(), geometry.end());
            const auto part = readGeometry(record.geometry);
            const GeoClass kind{record.type, label, record.scaleMinimum, distance};
            const auto close = nearWater(record, *part, distance, stop);
            use(record, *part, kind, close);
        }
    }

private:
    void sql(const char* statement) { sqliteCheck(database_.get(), sqlite3_exec(database_.get(), statement, nullptr, nullptr, nullptr)); }

    bool nearWater(const ChartFeature& record, const OGRGeometry& geometry, double distance, std::stop_token stop) {
        // Conservative central-angle distance in degrees. The longitude component
        // deliberately uses the equatorial scale when pruning settlements.
        const auto degrees = std::max(0., distance) / 111320.0;
        const auto& bounds = *record.bounds;
        fetchWater_->real(1, bounds.minX - degrees);
        fetchWater_->real(2, bounds.maxX + degrees);
        fetchWater_->real(3, bounds.minY - degrees);
        fetchWater_->real(4, bounds.maxY + degrees);
        bool close{};
        while (fetchWater_->row()) {
            checkStop(stop);
            const auto water = readGeometry(fetchWater_->bytes(0));
            if (distance < 0) close = geometry.Intersects(water.get());
            else if (const auto separation = geometry.Distance(water.get()); separation >= 0) close = separation <= degrees;
            if (close) break;
        }
        fetchWater_->reset();
        return close;
    }

    StagedFile file_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr, sqlite3_close};
    std::unique_ptr<Statement> storeWater_, storeExtent_, storePending_, fetchWater_;
};

class GdalThreadOption {
public:
    GdalThreadOption(const char* name, const char* value) : name_(name) {
        if (const auto* previous = CPLGetThreadLocalConfigOption(name_, nullptr)) previous_ = previous;
        CPLSetThreadLocalConfigOption(name_, value);
    }
    ~GdalThreadOption() { CPLSetThreadLocalConfigOption(name_, previous_ ? previous_->c_str() : nullptr); }
    GdalThreadOption(const GdalThreadOption&) = delete;
    GdalThreadOption& operator=(const GdalThreadOption&) = delete;

private:
    const char* name_;
    std::optional<std::string> previous_;
};

struct ScratchBudget {
    fs::path workspace;
    std::uintmax_t limit;
    std::stop_token stop;
    std::uintmax_t peak{};
    std::exception_ptr failure;
    std::chrono::steady_clock::time_point lastSample{};

    void check(bool force = false) {
        checkStop(stop);
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - lastSample < std::chrono::milliseconds(100)) return;
        lastSample = now;
        const auto available = fs::space(workspace).available;
        if (available < mib) throw ResourcePressure("OpenSeaMap ingestion exhausted free temporary storage");
        std::uintmax_t used{};
        for (const auto& item : fs::directory_iterator(workspace)) {
            if (!item.is_regular_file()) continue;
            const auto bytes = item.file_size();
            if (bytes > limit - std::min(limit, used)) throw ResourcePressure("OpenSeaMap ingestion exceeded the temporary disk budget");
            used += bytes;
        }
        peak = std::max(peak, used);
        if (used > limit) throw ResourcePressure("OpenSeaMap ingestion exceeded the temporary disk budget");
    }

    static int progress(double, const char*, void* data) noexcept {
        const auto budget = static_cast<ScratchBudget*>(data);
        try {
            budget->check();
            return TRUE;
        } catch (...) {
            budget->failure = std::current_exception();
            return FALSE;
        }
    }
};

struct DecoderCounts {
    struct Count { std::size_t retained{}, discarded{}; };
    std::map<std::string, Count, std::less<>> byClass;
    std::size_t retainedAttributes{}, discardedAttributes{};

    void log(std::uintmax_t scratchBytes) const {
        std::osyncstream output(std::clog);
        output << "OpenSeaMap decode filter=" << openSeaMapFilterVersion << " retained_attributes=" << retainedAttributes
               << " discarded_attributes=" << discardedAttributes << " approximate_peak_scratch_bytes=" << scratchBytes << '\n';
        for (const auto& [type, count] : byClass) {
            output << "OpenSeaMap filter " << type << " retained=" << count.retained << " discarded=" << count.discarded << '\n';
        }
    }
};

std::string_view discardedClass(const Tags& tags) {
    if (!value(tags, "highway").empty() || !value(tags, "railway").empty()) return "road-or-rail";
    if (!value(tags, "building").empty()) return "building";
    if (!value(tags, "shop").empty() || !value(tags, "amenity").empty() || !value(tags, "office").empty()) return "general-poi";
    if (!value(tags, "place").empty()) return "general-place";
    return "other";
}

std::string_view elementType(std::string_view layer, bool polygonWay) {
    if (layer == "points") return "node";
    if (layer == "lines" || polygonWay) return "way";
    return "relation";
}

std::optional<GeoClass> classify(const Tags& tags, int dimension, std::string_view mark) {
    const auto geographic = geography(tags, dimension);
    if (mark.empty()) return geographic;
    if (explicitLight(mark)) return GeoClass{"LightAllAround", "light"};
    auto type = seamarkType(mark);
    if (mark == "mooring") {
        const auto category = value(tags, "seamark:mooring:category");
        if (category == "dolphin" || category == "deviation_dolphin") type = "Dolphin";
        else if (category == "bollard") type = "Bollard";
        else if (category == "post" || category == "pile") type = "Pile";
        else if (category != "buoy") type = fallbackType;
    }
    if (mark == "bridge") {
        const auto category = value(tags, "seamark:bridge:category");
        constexpr std::string_view openings[]{"opening", "swing", "lifting", "lift", "bascule", "drawbridge", "retractable"};
        if (value(tags, "bridge") == "movable" || std::ranges::find(openings, category) != std::end(openings)) type = "SpanOpening";
    }
    const auto system = value(tags, "seamark:" + std::string(mark) + ":system");
    if ((mark.starts_with("buoy_") || mark.starts_with("beacon_")) && !system.empty() && system != "iala-a" && system != "iala-b") {
        type = fallbackType;
    }
    return GeoClass{type, mark, geographic ? geographic->scale : 0., 0., geographic && geographic->waterContext};
}

void writeOsmConfig(const fs::path& path) {
    std::ofstream stream;
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.open(path);
    // Older GDAL releases expect these keys before the first named section.
#if GDAL_VERSION_NUM >= GDAL_COMPUTE_VERSION(3, 10, 0)
    stream << "[general]\n";
#endif
    stream << "closed_ways_are_polygons=building,natural=water,natural=bay,natural=strait,"
              "landuse=reservoir,place=island,place=islet,waterway=riverbank,waterway=dock,"
              "leisure=marina,harbour,man_made=breakwater,man_made=pier,man_made=bridge,"
              "seamark:type=anchorage,seamark:type=harbour_basin,seamark:type=lock_basin,seamark:type=fairway\n"
              "report_all_tags=yes\n";
    for (const char* layer : {"points", "lines", "multipolygons", "multilinestrings", "other_relations"}) {
        stream << '[' << layer << "]\nosm_id=yes\nosm_version=yes\nosm_timestamp=yes\nall_tags=yes\n";
    }
    stream.close();
}

bool supportedTopology(const OGRGeometry& geometry) {
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint: case wkbMultiPoint: case wkbLineString: case wkbMultiLineString:
    case wkbPolygon: case wkbMultiPolygon:
        return true;
    default:
        return false;
    }
}

void sourceRecord(OGRFeature& row, std::string_view layer, std::size_t workingBytes, WaterContext& context,
                  DecoderCounts& counts, const ChartRecordConsumer& consume) {
    const auto data = std::string_view(row.GetFieldAsString("all_tags"));
    if (data.size() > workingBytes / 16) throw ResourcePressure("OpenSeaMap attributes exceed the ingestion memory budget");
    const auto tags = readTags(data);
    const auto* geometry = row.GetGeometryRef();
    if (tags.empty()) return; // Untagged GDAL dependency records do not become chart objects.
    auto mark = value(tags, "seamark:type");
    if (!explicitLight(mark) && seamarkType(mark) == fallbackType && !knownFallbackMark(mark)) mark = {};
    const auto kind = geometry && !geometry->IsEmpty() && supportedTopology(*geometry) ?
                      classify(tags, geometry->getDimension(), mark) : std::nullopt;
    if (!kind) {
        ++counts.byClass[std::string(discardedClass(tags))].discarded;
        counts.discardedAttributes += tags.size();
        return;
    }
    if (geometry->WkbSize() > workingBytes / 8) throw ResourcePressure("An OpenSeaMap geometry exceeds the ingestion memory budget");
    if (geometry->getDimension() == 2 && !geometry->IsValid()) {
        ++counts.byClass["invalid-polygon"].discarded;
        counts.discardedAttributes += tags.size();
        return;
    }
    const auto polygonWay = layer == "multipolygons" && *row.GetFieldAsString("osm_way_id");
    const auto id = number<std::int64_t>(row.GetFieldAsString(polygonWay ? "osm_way_id" : "osm_id"));
    if (!id || *id <= 0) throw std::runtime_error("OpenSeaMap features require a stable positive OSM identifier");
    ChartFeature record;
    record.sourceId = "openseamap:" + std::string(elementType(layer, polygonWay)) + ":" + std::to_string(*id);
    record.type = kind->type;
    record.sourceType = mark.empty() ? "osm:" + std::string(kind->label) : "seamark:" + std::string(mark);
    record.conversion = "OpenSeaMap community feature";
    record.scaleMinimum = kind->scale;
    record.sourceAttributes = filtered(tags, *kind, mark, counts.discardedAttributes);
    counts.retainedAttributes += record.sourceAttributes.size();
    const auto version = number<std::int64_t>(row.GetFieldAsString("osm_version"));
    if (version && *version > 0) record.sourceAttributes.push_back({"osmVersion", *version});
    if (const auto timestamp = std::string_view(row.GetFieldAsString("osm_timestamp")); !timestamp.empty()) {
        record.sourceAttributes.push_back({"osmTimestamp", std::string(timestamp)});
    }
    normalize(record, *kind, mark);
    if ((record.type == "LateralBuoy" || record.type == "LateralBeacon") &&
        !featureAttribute(record.attributes, "categoryOfLateralMark")) record.type = fallbackType;
    if ((record.type == "CardinalBuoy" || record.type == "CardinalBeacon") &&
        !featureAttribute(record.attributes, "categoryOfCardinalMark")) record.type = fallbackType;
    geometryOf(record, *geometry, workingBytes);
    if (kind->waterContext) context.water(record);
    if (kind->waterDistanceM != 0) {
        context.pending(record, *kind);
        return;
    }
    ++counts.byClass[std::string(kind->label)].retained;
    publishObject(record, *geometry, *kind, mark, workingBytes, consume);
}

std::string surfacePath(const fs::path& input) {
    if (input.extension() != ".zip") return input.string();
    const auto archive = "/vsizip/" + input.string();
    char** entries = VSIReadDirRecursive(archive.c_str());
    std::string result;
    for (char** entry = entries; entry && *entry; ++entry) {
        const auto member = fs::path(*entry).lexically_normal();
        if (member.is_absolute() || member.string().starts_with("../") || member.extension() != ".shp") continue;
        if (!result.empty()) {
            CSLDestroy(entries);
            throw std::runtime_error("OpenSeaMap polygon archive contains multiple shapefiles: " + input.string());
        }
        result = archive + '/' + member.string();
    }
    CSLDestroy(entries);
    if (result.empty()) throw std::runtime_error("OpenSeaMap polygon archive has no shapefile: " + input.string());
    return result;
}

// The PBF header consists of a BlobHeader framing one Blob. Protobuf fields
// unrelated to snapshot provenance can be skipped without parsing any objects.
class PbfFields {
public:
    explicit PbfFields(std::string_view bytes) : bytes_(bytes) {}
    [[nodiscard]] bool field(unsigned& fieldNumber, std::uint64_t& integer, std::string_view& content) {
        const auto key = varint();
        if (!key || key > std::numeric_limits<unsigned>::max()) return false;
        fieldNumber = static_cast<unsigned>(key >> 3);
        integer = 0;
        content = {};
        switch (key & 7) {
        case 0: integer = varint(); return !failed_;
        case 1: return take(8).size() == 8;
        case 2: {
            const auto length = varint();
            content = take(length);
            return !failed_;
        }
        case 5: return take(4).size() == 4;
        default: return false;
        }
    }

private:
    std::uint64_t varint() {
        std::uint64_t value{};
        for (unsigned offset = 0; offset < 64 && !bytes_.empty(); offset += 7) {
            const auto next = static_cast<unsigned char>(bytes_.front());
            bytes_.remove_prefix(1);
            if (offset == 63 && next > 1) break;
            value |= static_cast<std::uint64_t>(next & 127) << offset;
            if (next < 128) return value;
        }
        failed_ = true;
        return 0;
    }
    std::string_view take(std::uint64_t size) {
        if (size > bytes_.size()) {
            failed_ = true;
            return {};
        }
        const auto content = bytes_.substr(0, static_cast<std::size_t>(size));
        bytes_.remove_prefix(content.size());
        return content;
    }

    std::string_view bytes_;
    bool failed_{};
};

std::optional<std::string> utcTimestamp(std::uint64_t seconds) {
    if (!seconds || seconds > static_cast<std::uint64_t>(std::numeric_limits<std::time_t>::max())) return {};
    const auto timestamp = static_cast<std::time_t>(seconds);
    std::tm date{};
    std::array<char, 40> output{};
    if (gmtime_r(&timestamp, &date) && std::strftime(output.data(), output.size(), "%Y-%m-%dT%H:%M:%SZ", &date)) {
        return std::string(output.data());
    }
    return {};
}

} // namespace

std::optional<std::string> openSeaMapSnapshotTimestamp(const fs::path& input) {
    if (input.extension() != ".pbf") return {};
    std::ifstream file(input, std::ios::binary);
    std::array<unsigned char, 4> length{};
    if (!file.read(reinterpret_cast<char*>(length.data()), length.size())) return {};
    const auto headerSize = (std::uint32_t(length[0]) << 24) | (std::uint32_t(length[1]) << 16) |
                            (std::uint32_t(length[2]) << 8) | length[3];
    constexpr unsigned maxHeaderBytes = 64 * 1024;
    if (!headerSize || headerSize >= maxHeaderBytes) return {};
    std::string header(headerSize, '\0');
    if (!file.read(header.data(), header.size())) return {};
    PbfFields fields(header);
    unsigned id{};
    std::uint64_t integer{};
    std::string_view bytes, type;
    std::uint64_t blobSize{};
    while (fields.field(id, integer, bytes)) {
        if (id == 1) type = bytes;
        if (id == 3) blobSize = integer;
    }
    if (type != "OSMHeader" || !blobSize || blobSize > maxHeaderBytes) return {};
    std::string blob(static_cast<std::size_t>(blobSize), '\0');
    if (!file.read(blob.data(), blob.size())) return {};
    PbfFields block(blob);
    std::string_view data, compressed;
    std::uint64_t rawSize{};
    while (block.field(id, integer, bytes)) {
        if (id == 1) data = bytes;
        if (id == 2) rawSize = integer;
        if (id == 3) compressed = bytes;
    }
    std::string expanded;
    if (data.empty() && !compressed.empty() && rawSize && rawSize <= maxHeaderBytes) {
        expanded.resize(static_cast<std::size_t>(rawSize));
        std::size_t actual{};
        if (CPLZLibInflate(compressed.data(), compressed.size(), expanded.data(), expanded.size(), &actual) &&
            actual == expanded.size()) data = expanded;
    }
    PbfFields metadata(data);
    while (metadata.field(id, integer, bytes)) {
        if (id == 32) return utcTimestamp(integer);
    }
    return {};
}

void decodeOpenSeaMap(const fs::path& input, const fs::path& workspace, std::size_t workingBytes,
                      std::stop_token stop, const ChartRecordConsumer& consume, std::uintmax_t temporaryDiskBytes) {
    registerGdalDrivers();
    checkStop(stop);
    if (workingBytes < minimumWorkspace) throw ResourcePressure("OpenSeaMap ingestion needs at least 32 MiB of working memory");
    if (!fs::is_regular_file(input) || (input.extension() != ".osm" && input.extension() != ".pbf")) {
        throw std::runtime_error("OpenSeaMap import requires a local .osm or .osm.pbf file");
    }
    if (!GetGDALDriverManager()->GetDriverByName("OSM")) throw std::runtime_error("GDAL has no OpenStreetMap vector driver");
    fs::create_directories(workspace);
    ScratchBudget budget{workspace, temporaryDiskBytes, stop, 0, {}, {}};
    const StagedFile config(workspace / "osmconf.ini");
    writeOsmConfig(config.path());
    const GdalThreadOption temporary("CPL_TMPDIR", workspace.c_str());
    const GdalThreadOption visibleIndex("OSM_UNLINK_TMPFILE", "NO");
    const GdalThreadOption sqliteCache("OSM_SQLITE_CACHE", "4");
    const GdalThreadOption keyCache("OSM_MAX_INDEXED_KEYS", "1024");
    const GdalThreadOption valueCache("OSM_MAX_INDEXED_VALUES_PER_KEY", "64");
    const auto configOption = "CONFIG_FILE=" + config.path().string();
    const auto maxCache = "MAX_TMPFILE_SIZE=" + std::to_string(std::clamp(workingBytes / 16 / mib, std::size_t{1}, std::size_t{8}));
    const char* drivers[]{"OSM", nullptr};
    // The SQLite node index also works with out-of-order and sparse raw IDs.
    const char* options[]{configOption.c_str(), maxCache.c_str(), "USE_CUSTOM_INDEXING=NO", "INTERLEAVED_READING=YES", nullptr};
    std::osyncstream(std::clog) << "Decoding OpenSeaMap " << input.filename().string() << '\n';
    OgrDataset source(static_cast<GDALDataset*>(GDALOpenEx(input.c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                                          drivers, options, nullptr)), GDALClose);
    if (!source) throw std::runtime_error("Cannot open OpenSeaMap source " + input.string());
    WaterContext context(workspace);
    DecoderCounts counts;
    CPLErrorReset();
    for (;;) {
        checkStop(stop);
        OGRLayer* layer{};
        const OgrFeature row(source->GetNextFeature(&layer, nullptr, ScratchBudget::progress, &budget), OGRFeature::DestroyFeature);
        if (budget.failure) std::rethrow_exception(budget.failure);
        if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("OpenSeaMap source decode failed: " + std::string(CPLGetLastErrorMsg()));
        if (!row) break;
        if (!layer) throw std::runtime_error("OpenSeaMap decoder did not report the source layer");
        sourceRecord(*row, layer->GetName(), workingBytes, context, counts, consume);
        budget.check();
    }
    budget.check(true);
    source.reset();
    context.ready();
    context.visit([&](ChartFeature& record, const OGRGeometry& geometry, const GeoClass& kind, bool close) {
        const auto label = std::string(kind.label);
        if (!close) {
            ++counts.byClass[label].discarded;
            const auto tagCount = std::ranges::count_if(record.sourceAttributes, [](const auto& attribute) {
                return attribute.code != "osmVersion" && attribute.code != "osmTimestamp";
            });
            counts.discardedAttributes += tagCount;
            counts.retainedAttributes -= tagCount;
            return;
        }
        ++counts.byClass[label].retained;
        publishObject(record, geometry, kind, {}, workingBytes, consume);
        budget.check();
    }, stop);
    budget.check(true);
    counts.log(budget.peak);
}

void decodeOpenSeaMapSurface(const fs::path& input, const OGRGeometry& footprint,
                             bool water, std::size_t workingBytes, std::stop_token stop,
                             const ChartRecordConsumer& consume) {
    registerGdalDrivers();
    checkStop(stop);
    const auto path = surfacePath(input);
    const char* drivers[]{"ESRI Shapefile", "GeoJSON", "GPKG", "FlatGeobuf", nullptr};
    OgrDataset source(static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_VERBOSE_ERROR,
                                                          drivers, nullptr, nullptr)), GDALClose);
    if (!source) throw std::runtime_error("Cannot open OpenSeaMap polygon source " + input.string());
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    wgs84.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    const auto category = std::string(water ? "marine-water" : "land-surface");
    std::size_t retained{};
    for (int layerNumber{}; layerNumber < source->GetLayerCount(); ++layerNumber) {
        checkStop(stop);
        auto* layer = source->GetLayer(layerNumber);
        if (!layer || !layer->GetSpatialRef()) throw std::runtime_error("OpenSeaMap polygon source has no coordinate reference system");
        OGRSpatialReference crs(*layer->GetSpatialRef());
        crs.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        const bool project = !crs.IsSame(&wgs84);
        std::unique_ptr<OGRGeometry> query(footprint.clone());
        if (project) {
            query->assignSpatialReference(&wgs84);
            if (query->transformTo(&crs) != OGRERR_NONE) throw std::runtime_error("Cannot project OpenSeaMap polygon selection");
        }
        layer->SetSpatialFilter(query.get());
        while (const OgrFeature row{layer->GetNextFeature(), OGRFeature::DestroyFeature}) {
            checkStop(stop);
            const auto geometry = row->GetGeometryRef();
            if (!geometry || geometry->IsEmpty() || geometry->getDimension() != 2) continue;
            if (geometry->WkbSize() > workingBytes / 8) throw ResourcePressure("An OpenSeaMap source polygon exceeds the ingestion memory budget");
            std::unique_ptr<OGRGeometry> polygon(geometry->clone());
            if (project) {
                polygon->assignSpatialReference(&crs);
                if (polygon->transformTo(&wgs84) != OGRERR_NONE) throw std::runtime_error("Cannot project OpenSeaMap surface");
            }
            std::unique_ptr<OGRGeometry> clipped(polygon->Intersection(&footprint));
            if (!clipped) throw std::runtime_error("Cannot clip OpenSeaMap surface to dataset coverage");
            std::size_t piece{};
            const auto emit = [&](const OGRGeometry& part) {
                if (part.IsEmpty() || part.getDimension() != 2) return;
                ChartFeature record;
                record.sourceId = "openseamap:" + category + ":" + std::to_string(layerNumber) + ":" +
                                  std::to_string(row->GetFID()) + ":" + std::to_string(piece++);
                record.sourceType = "osm:" + category;
                record.type = water ? waterType : "LandArea";
                record.conversion = "OpenStreetMap coastline-derived polygon";
                record.sourceAttributes.push_back({"geometrySource", input.filename().string()});
                geometryOf(record, part, workingBytes);
                consume(record);
                ++retained;
            };
            if (wkbFlatten(clipped->getGeometryType()) == wkbGeometryCollection) {
                for (const auto* part : *clipped->toGeometryCollection()) emit(*part);
            } else emit(*clipped);
        }
    }
    std::osyncstream(std::clog) << "OpenSeaMap " << category << " polygons=" << retained << '\n';
}

} // namespace chart
