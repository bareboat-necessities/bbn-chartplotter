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
#include <numbers>
#include <numeric>
#include <ranges>
#include <span>
#include <syncstream>
#include <type_traits>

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
constexpr std::string_view shorelineRoad = "OpenSeaMapShorelineRoad";
constexpr std::string_view shorelineBuilding = "OpenSeaMapShorelineBuilding";
constexpr std::string_view divingSite = "OpenSeaMapDivingSite";
constexpr std::string_view kayakAccess = "OpenSeaMapKayakAccess";
constexpr std::string_view reefOrShoal = "OpenSeaMapReefOrShoal";
constexpr std::string_view coastalRock = "OpenSeaMapCoastalRock";
constexpr std::string_view coastalCliff = "OpenSeaMapCoastalCliff";
constexpr std::string_view intertidalArea = "OpenSeaMapIntertidalArea";
constexpr std::string_view shoreSediment = "OpenSeaMapShoreSediment";
constexpr std::string_view ordinaryMooring = "OpenSeaMapMooring";
constexpr double shorelineMetres = 50.;
constexpr double coastalVicinity = 300.;
constexpr double crossingWater = -1.;
constexpr double withinWetSurface = -2.;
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

bool among(std::string_view value, std::initializer_list<std::string_view> choices) {
    return std::ranges::find(choices, value) != choices.end();
}

bool underwater(const Tags& tags) {
    return value(tags, "location") == "underwater" || value(tags, "submarine") == "yes";
}

bool ordinaryWaterway(std::string_view value) {
    return among(value, {"river", "canal", "stream", "tidal_channel", "fairway"});
}

bool ordinaryWaterArea(const Tags& tags) {
    const auto natural = value(tags, "natural");
    const auto waterway = value(tags, "waterway");
    if (among(value(tags, "water"), {"wastewater", "sewage", "basin", "fishpond", "reflecting_pool", "swimming_pool"})) return false;
    return natural == "water" || value(tags, "landuse") == "reservoir" || among(waterway, {"riverbank", "dock"}) ||
           (value(tags, "area") == "yes" && ordinaryWaterway(waterway));
}

bool ordinaryRestrictedWater(const Tags& tags) {
    return value(tags, "access") == "no" || value(tags, "boat") == "no" || value(tags, "landuse") == "military";
}

bool aerialCrossing(std::string_view value) {
    return explicitlySet(value) && !among(value, {"pylon", "station", "construction", "proposed", "abandoned", "disused"});
}

// The class is used to decide if the shape is worth staging. No source tag
// from an ordinary street or building survives this stage.
std::optional<GeoClass> shorelineContext(const Tags& tags, int dimension) {
    if (dimension == 1 && !explicitlySet(value(tags, "tunnel")) && value(tags, "location") != "underground") {
        constexpr std::string_view streets[]{"primary", "secondary", "tertiary", "unclassified", "residential",
                                              "living_street", "service", "pedestrian"};
        if (std::ranges::find(streets, value(tags, "highway")) != std::end(streets)) {
            return GeoClass{shorelineRoad, "shoreline-road", 15000, shorelineMetres};
        }
    }
    const auto building = value(tags, "building");
    if (dimension == 2 && explicitlySet(building) && building != "construction" && building != "demolished" &&
        building != "ruins" && building != "roof") {
        return GeoClass{shorelineBuilding, "shoreline-building", 15000, shorelineMetres};
    }
    return {};
}

bool isShorelineContext(std::string_view type) {
    return type == shorelineRoad || type == shorelineBuilding;
}

std::optional<GeoClass> waterService(const Tags& tags, int dimension) {
    constexpr double localScale = 35000;
    constexpr double shoreDistance = coastalVicinity;
    const auto waterway = value(tags, "waterway");
    const auto amenity = value(tags, "amenity");
    const auto leisure = value(tags, "leisure");
    const auto boat = value(tags, "boat");
    const auto canoe = value(tags, "canoe");
    const auto boatAccess = among(boat, {"yes", "designated", "permissive", "customers"});
    const auto watersideFuel = value(tags, "fuel:diesel") == "yes" &&
        (among(value(tags, "man_made"), {"pier", "quay"}) || waterway == "dock" || leisure == "marina" ||
         among(value(tags, "mooring"), {"yes", "public", "private", "commercial"}));
    if (boat != "no" && (waterway == "fuel" || (amenity == "fuel" && (boatAccess || watersideFuel)))) {
        return GeoClass{"SmallCraftFacility", "marine-fuel", localScale, shoreDistance};
    }
    if (waterway == "boatyard" || (value(tags, "shop") == "boat" && value(tags, "boat:repair") == "yes")) {
        return GeoClass{"SmallCraftFacility", "boatyard", localScale, shoreDistance};
    }
    if (value(tags, "industrial") == "shipyard" || value(tags, "man_made") == "shipyard") {
        return GeoClass{"HarbourFacility", "shipyard", localScale, shoreDistance};
    }
    if (value(tags, "shop") == "chandlery" || (value(tags, "shop") == "boat" && value(tags, "boat:parts") == "yes")) {
        return GeoClass{"SmallCraftFacility", "marine-supply", localScale, shoreDistance};
    }
    if (amenity == "boat_rental") return GeoClass{"SmallCraftFacility", "boat-rental", localScale, shoreDistance};
    if (amenity == "boat_storage") return GeoClass{"SmallCraftFacility", "boat-storage", localScale, shoreDistance};
    if (amenity == "ferry_terminal") return GeoClass{"HarbourFacility", "ferry-terminal", 80000, shoreDistance};
    if (among(value(tags, "emergency"), {"lifeguard", "marine_rescue"})) {
        return GeoClass{"RescueStation", "marine-rescue", localScale, shoreDistance};
    }
    if (waterway == "sanitary_dump_station" || (amenity == "sanitary_dump_station" && boatAccess)) {
        return GeoClass{"SmallCraftFacility", "marine-sanitation", localScale, shoreDistance};
    }
    if (leisure == "slipway") return GeoClass{"SmallCraftFacility", "slipway", localScale, shoreDistance};
    if (dimension == 0 && ((waterway == "access_point" && (canoe == "yes" || canoe == "designated" || canoe == "permissive")) ||
        canoe == "put_in" || canoe == "take_out" || canoe == "put_in;take_out" || canoe == "take_out;put_in")) {
        return GeoClass{kayakAccess, "kayak-access", localScale, shoreDistance};
    }
    if (value(tags, "sport") == "scuba_diving" && value(tags, "scuba_diving:divespot") == "yes" &&
        leisure != "swimming_pool" && leisure != "sports_centre" && value(tags, "indoor") != "yes") {
        return GeoClass{divingSite, "diving-site", localScale, shoreDistance};
    }
    return {};
}

std::optional<GeoClass> ordinaryMarineObject(const Tags& tags, int dimension) {
    const auto natural = value(tags, "natural");
    const auto manMade = value(tags, "man_made");
    const auto power = value(tags, "power");
    const auto offshore = value(tags, "location") == "offshore";
    const auto submerged = underwater(tags);
    if (value(tags, "historic") == "wreck") return GeoClass{"Wreck", "wreck", 150000, submerged || offshore ? 0. : coastalVicinity};
    if (among(natural, {"reef", "shoal"})) return GeoClass{reefOrShoal, natural, 150000};
    if (among(natural, {"rock", "bare_rock"})) return GeoClass{coastalRock, natural, 70000, submerged || offshore ? 0. : coastalVicinity};
    if (natural == "cliff") return GeoClass{coastalCliff, "cliff", 70000, coastalVicinity};
    if (dimension == 2 && natural == "wetland" && among(value(tags, "wetland"), {"tidalflat", "saltmarsh"})) {
        return GeoClass{intertidalArea, "intertidal", 150000};
    }
    if (among(natural, {"mud", "sand", "shingle", "beach"})) return GeoClass{shoreSediment, "shore-sediment", 70000, coastalVicinity};
    if (dimension == 1 && submerged) {
        if (manMade == "pipeline") return GeoClass{"PipelineSubmarineOnLand", "submarine-pipeline", 300000};
        if (power == "cable") return GeoClass{"CableSubmarine", "submarine-cable", 300000};
    }
    if (dimension == 1 && !submerged && !among(value(tags, "location"), {"underground", "underwater"}) &&
        !explicitlySet(value(tags, "tunnel"))) {
        if (among(power, {"line", "minor_line"})) return GeoClass{"CableOverhead", "overhead-cable", 65000, withinWetSurface};
        if (aerialCrossing(value(tags, "aerialway"))) return GeoClass{"Conveyor", "aerialway", 65000, withinWetSurface};
    }
    if (manMade == "offshore_platform") return GeoClass{"OffshorePlatform", "offshore-platform", 350000};
    if (offshore && power == "generator" && value(tags, "generator:source") == "wind") {
        return GeoClass{"WindTurbine", "offshore-wind", 250000};
    }
    if (among(value(tags, "mooring"), {"yes", "private", "public", "commercial"})) {
        return GeoClass{ordinaryMooring, "mooring", 35000, coastalVicinity};
    }
    if (dimension == 2 && value(tags, "boundary") == "protected_area" && value(tags, "marine") == "yes") {
        return GeoClass{"RestrictedArea", "marine-reserve", 250000, withinWetSurface};
    }
    if (dimension == 2 && value(tags, "landuse") == "military") {
        return GeoClass{"RestrictedArea", "marine-military", 175000, withinWetSurface};
    }
    return {};
}

bool openingBridge(const Tags& tags) {
    return value(tags, "bridge") != "no" && (among(value(tags, "bridge"), {"movable", "swing", "bascule", "lift"}) ||
           among(value(tags, "bridge:movable"), {"bascule", "drawbridge", "lift", "swing", "retractable", "submersible", "yes"}));
}

std::optional<GeoClass> geography(const Tags& tags, int dimension) {
    const auto natural = value(tags, "natural");
    const auto landuse = value(tags, "landuse");
    const auto water = value(tags, "water");
    const auto waterway = value(tags, "waterway");
    const auto manMade = value(tags, "man_made");
    const auto place = value(tags, "place");
    const auto named = !value(tags, "name").empty() || !value(tags, "name:en").empty();
    if (dimension == 1 && value(tags, "route") == "ferry") return GeoClass{"FerryRoute", "ferry-route"};
    if (dimension == 1 && waterway == "fairway") return GeoClass{"Fairway", "fairway", 0, 0, true};
    if (dimension == 2 && waterway == "fairway" && value(tags, "area") == "yes") return GeoClass{"Fairway", "fairway"};
    if (natural == "coastline" && dimension == 1) return GeoClass{"Coastline", "coastline", 0, 0, true};
    if ((place == "island" || place == "islet") && dimension == 2) return GeoClass{"LandArea", "island", 250000};
    if (waterway == "lock_gate") return GeoClass{"Gate", "lock"};
    if (value(tags, "lock") == "yes" && (ordinaryWaterway(waterway) || water == "lock")) {
        return GeoClass{"LockBasin", "lock-basin", 25000, 0, dimension > 0};
    }
    if (value(tags, "lock") == "yes") return GeoClass{"LockBasin", "lock-basin", 25000, 50};
    if (waterway == "dam" || waterway == "weir") return GeoClass{"Dam", waterway, 70000};
    if (waterway == "waterfall") return GeoClass{"Waterfall", "waterfall", 70000};
    if (waterway == "dock" && dimension == 2) return GeoClass{"DockArea", "dock", 35000, 0, true};
    if (dimension == 2 && ordinaryWaterArea(tags)) {
        if (water == "river" || waterway == "riverbank") return GeoClass{"River", "river", 175000, 0, true};
        if (waterway == "river") return GeoClass{"River", "river", 175000, 0, true};
        if (water == "canal" || waterway == "canal") return GeoClass{"Canal", "canal", 100000, 0, true};
        if (water == "tidal_channel" || water == "channel" || waterway == "tidal_channel") {
            return GeoClass{waterType, "tidal-channel", 150000, 0, true};
        }
        if (water == "lake" || water == "reservoir" || landuse == "reservoir") {
            return GeoClass{"Lake", "lake", 250000, 0, true};
        }
        return GeoClass{waterType, "water", 300000, 0, water != "pond"};
    }
    if (dimension == 1 && ordinaryWaterway(waterway)) {
        if (waterway == "stream") {
            const auto navigable = among(value(tags, "boat"), {"yes", "designated"});
            return GeoClass{"River", "stream", 45000, 0, navigable};
        }
        return GeoClass{waterway == "river" ? "River" : "Canal", "waterway", 175000, 0, true};
    }
    if (manMade == "lighthouse" || value(tags, "building") == "lighthouse") return GeoClass{"Landmark", "lighthouse", 300000};
    if (auto service = waterService(tags, dimension)) return service;
    if (manMade == "embankment") return GeoClass{"ShorelineConstruction", "embankment", 45000, coastalVicinity};
    if (among(manMade, {"pier", "breakwater", "groyne", "quay", "seawall"})) {
        return GeoClass{"ShorelineConstruction", manMade, 45000};
    }
    if (manMade == "harbour" || value(tags, "harbour") == "yes" || landuse == "harbour" || value(tags, "industrial") == "port") {
        return GeoClass{"HarbourFacility", "harbour", 180000};
    }
    if (value(tags, "leisure") == "marina") return GeoClass{"SmallCraftFacility", "marina", 80000};
    if (value(tags, "bridge") != "no" && (manMade == "bridge" || openingBridge(tags) ||
        (dimension == 1 && among(value(tags, "bridge"), {"yes", "viaduct", "suspension", "aqueduct"})))) {
        return GeoClass{openingBridge(tags) ? "SpanOpening" : "Bridge", "bridge", 40000, crossingWater};
    }
    if (auto marine = ordinaryMarineObject(tags, dimension)) return marine;
    if (manMade == "water_tower") return GeoClass{"SiloTank", "water-tower", 100000, 1000};
    if (among(manMade, {"tower", "chimney", "mast", "flagpole"})) return GeoClass{"Landmark", manMade, 100000, 1000};
    if (value(tags, "building") == "church") return GeoClass{"Landmark", "church", 80000, 650};
    if (value(tags, "historic") == "monument") return GeoClass{"Landmark", "monument", 80000, 650};
    if (!named) return {};
    if (place == "sea" || place == "ocean" || natural == "bay" || natural == "strait" || natural == "cape" ||
        place == "island" || place == "islet") {
        if (dimension > 0 && (place == "sea" || place == "ocean" || natural == "bay" || natural == "strait")) {
            return GeoClass{"SeaAreaNamedWaterArea", "named-water", 3500000};
        }
        return GeoClass{nameType, "geographic-name", place == "sea" || place == "ocean" ? 3500000. : 300000.};
    }
    if (dimension != 0) return {};
    if (place == "city") return GeoClass{nameType, "city", 750000, 12000};
    if (place == "town") return GeoClass{nameType, "town", 350000, 6000};
    if (place == "village" || place == "suburb") return GeoClass{nameType, place, 130000, 2200};
    if (place == "hamlet") return GeoClass{nameType, "hamlet", 50000, 900};
    if (natural == "peak") {
        const auto tall = measure(value(tags, "ele")).value_or(0) >= 300;
        return GeoClass{nameType, "peak", 220000, tall ? 8000. : 3000.};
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
    {"navigation_line", "NavigationLine"}, {"recommended_track", "RecommendedTrack"},
    {"ferry_route", "FerryRoute"}, {"recommended_route_centreline", "RecommendedRouteCentreline"},
    {"recommended_traffic_lane", "RecommendedTrafficLanePart"}, {"two-way_route", "TwoWayRoutePart"},
    {"deep_water_route_centreline", "DeepWaterRouteCentreline"}, {"deep_water_route", "DeepWaterRoutePart"},
    {"restricted_area", "RestrictedArea"}, {"caution_area", "CautionArea"}, {"precautionary_area", "PrecautionaryArea"},
    {"inshore_traffic_zone", "InshoreTrafficZone"}, {"separation_line", "SeparationZoneOrLine"},
    {"separation_zone", "SeparationZoneOrLine"}, {"separation_lane", "TrafficSeparationSchemeLanePart"},
    {"separation_boundary", "TrafficSeparationSchemeBoundary"}, {"separation_crossing", "TrafficSeparationSchemeCrossing"},
    {"separation_roundabout", "TrafficSeparationSchemeRoundabout"},
    {"cable_submarine", "CableSubmarine"}, {"cable_area", "CableArea"},
    {"cable_overhead", "CableOverhead"}, {"pipeline_overhead", "PipelineOverhead"}, {"conveyor", "Conveyor"},
    {"pipeline_submarine", "PipelineSubmarineOnLand"}, {"pipeline_area", "SubmarinePipelineArea"},
    {"crane", "Crane"}, {"dry_dock", "DryDock"}, {"floating_dock", "FloatingDock"}, {"pontoon", "Pontoon"},
    {"rescue_station", "RescueStation"}, {"offshore_platform", "OffshorePlatform"}, {"dolphin", "Dolphin"},
    {"bollard", "Bollard"}, {"rapids", "Rapids"}, {"sea_area", "SeaAreaNamedWaterArea"}, {"topmark", "Topmark"},
};

std::string_view seamarkType(std::string_view mark) {
    const auto found = std::ranges::find(seamarkTypes, mark, &std::pair<std::string_view, std::string_view>::first);
    return found != std::end(seamarkTypes) ? found->second : fallbackType;
}

bool explicitLight(std::string_view seamark) {
    return seamark == "light_major" || seamark == "light_minor" || seamark == "light";
}

std::vector<FeatureAttribute> filtered(const Tags& tags, const GeoClass& kind, std::size_t& countDiscarded) {
    const auto mixedBridge = kind.label == "bridge" && (!value(tags, "highway").empty() || !value(tags, "railway").empty());
    const auto nauticalService = kind.type == "SmallCraftFacility" || kind.type == "HarbourFacility" ||
                                 kind.type == kayakAccess || kind.type == divingSite;
    const auto nauticalBusiness = kind.label == "marine-fuel" || kind.label == "boatyard" ||
        kind.label == "marine-supply" || kind.label == "shipyard" || kind.label == "marine-sanitation" ||
        kind.label == "boat-rental" || kind.label == "boat-storage" || kind.label == "marine-rescue" || kind.label == "ferry-terminal";
    const auto restriction = (ordinaryWaterArea(tags) && ordinaryRestrictedWater(tags)) ||
        kind.label == "marine-reserve" || kind.label == "marine-military";
    const auto overhead = among(kind.type, {"Bridge", "SpanOpening", "CableOverhead", "Conveyor", "PipelineOverhead"});
    const auto underwaterInfrastructure = among(kind.type, {"CableSubmarine", "PipelineSubmarineOnLand"});
    const auto waterwayHeight = ordinaryWaterway(value(tags, "waterway")) &&
        value(tags, "highway").empty() && value(tags, "railway").empty() && !overhead;
    const auto namedSeamark = !value(tags, "seamark:name").empty();
    const auto hasGenericBusiness = !value(tags, "shop").empty() || !value(tags, "office").empty() ||
        (!value(tags, "amenity").empty() && value(tags, "amenity") != "ferry_terminal");
    std::vector<FeatureAttribute> accepted;
    for (const auto& [tag, text] : tags) {
        const std::string_view key(tag);
        if (key.starts_with("seamark:")) {
            accepted.push_back({tag, text});
            continue;
        }
        bool allowed{};
        if (key == "name" || key == "name:en") {
            const auto namedChurch = kind.label == "church" && value(tags, "amenity") == "place_of_worship";
            allowed = !mixedBridge && !namedSeamark && (!hasGenericBusiness || nauticalBusiness || namedChurch) &&
                      value(tags, "highway").empty() && value(tags, "railway").empty();
        }
        if (key == "natural") {
            constexpr std::string_view natural[]{"coastline", "water", "bay", "strait", "cape", "peak", "reef", "shoal", "rock",
                "bare_rock", "cliff", "wetland", "mud", "sand", "shingle", "beach"};
            allowed = std::ranges::find(natural, text) != std::end(natural);
        }
        if (key == "place") {
            constexpr std::string_view places[]{"island", "islet", "sea", "ocean", "city", "town", "village", "suburb", "hamlet"};
            allowed = std::ranges::find(places, text) != std::end(places) &&
                (kind.type == nameType || kind.label == "island" || kind.label == "named-water");
        }
        if (key == "waterway") {
            constexpr std::string_view ways[]{"canal", "river", "stream", "riverbank", "tidal_channel", "dock", "lock_gate", "fairway",
                "dam", "weir", "waterfall"};
            allowed = std::ranges::find(ways, text) != std::end(ways);
            if (nauticalService && (text == "fuel" || text == "boatyard" || text == "sanitary_dump_station" || text == "access_point")) {
                allowed = true;
            }
        }
        if (key == "water") {
            constexpr std::string_view waters[]{"lake", "river", "canal", "reservoir", "pond", "lagoon", "oxbow",
                "stream_pool", "moat", "tidal_channel", "channel", "lock"};
            allowed = std::ranges::find(waters, text) != std::end(waters);
        }
        if (key == "man_made") {
            constexpr std::string_view structures[]{"pier", "breakwater", "groyne", "quay", "seawall", "embankment", "lighthouse", "harbour",
                "bridge", "water_tower", "tower", "chimney", "mast", "flagpole", "offshore_platform"};
            allowed = std::ranges::find(structures, text) != std::end(structures);
            if (kind.label == "shipyard" && text == "shipyard") allowed = true;
            if (kind.label == "submarine-pipeline" && text == "pipeline") allowed = true;
        }
        if (key == "landuse") allowed = text == "reservoir" || (kind.label == "harbour" && text == "harbour") ||
            (restriction && text == "military");
        if (key == "leisure") allowed = text == "marina" || (kind.label == "slipway" && text == "slipway");
        if (key == "route") allowed = kind.type == "FerryRoute" && text == "ferry";
        if (key == "industrial") allowed = (kind.label == "shipyard" && text == "shipyard") || (kind.label == "harbour" && text == "port");
        if (key == "wetland") allowed = kind.type == intertidalArea && among(text, {"tidalflat", "saltmarsh"});
        if (key == "historic") allowed = (kind.label == "wreck" && text == "wreck") || (kind.label == "monument" && text == "monument");
        if (key == "building") allowed = kind.label == "church" && text == "church";
        if (key == "mooring") allowed = kind.type == ordinaryMooring && among(text, {"yes", "private", "public", "commercial"});
        if (key == "amenity") allowed = (kind.label == "marine-fuel" && text == "fuel") ||
            (kind.label == "boat-rental" && text == "boat_rental") || (kind.label == "boat-storage" && text == "boat_storage") ||
            (kind.label == "ferry-terminal" && text == "ferry_terminal");
        if (key == "fuel:diesel") allowed = kind.label == "marine-fuel" && among(text, {"yes", "no"});
        if (key == "shop") allowed = kind.label == "marine-supply" && text == "chandlery";
        if (key == "emergency") allowed = kind.label == "marine-rescue" && among(text, {"lifeguard", "marine_rescue"});
        if (key == "maxheight") allowed = overhead || waterwayHeight;
        if (key == "maxheight:marine") allowed = overhead || waterwayHeight;
        if (key == "aerialway") allowed = kind.label == "aerialway" && aerialCrossing(text);
        if (key == "power") allowed = (kind.label == "overhead-cable" && among(text, {"line", "minor_line"})) ||
            (kind.label == "submarine-cable" && text == "cable") || (kind.label == "offshore-wind" && text == "generator");
        if (key == "generator:source") allowed = kind.label == "offshore-wind" && text == "wind";
        if (key == "location") allowed = (underwaterInfrastructure && text == "underwater") ||
            (among(kind.label, {"offshore-wind", "offshore-platform", "wreck", "rock", "bare_rock"}) &&
             among(text, {"offshore", "underwater"}));
        if (key == "submarine") allowed = (underwaterInfrastructure || among(kind.type, {"Wreck", coastalRock})) && text == "yes";
        if (key == "boundary") allowed = kind.label == "marine-reserve" && text == "protected_area";
        if (key == "marine") allowed = kind.label == "marine-reserve" && text == "yes";
        if (key == "access") allowed = restriction && text == "no";
        if (key == "boat:repair") allowed = kind.label == "boatyard" && text == "yes";
        if (key == "boat:parts") allowed = kind.label == "marine-supply" && text == "yes";
        if (key == "canoe" && kind.type == kayakAccess) allowed = true;
        if (key == "sport" && kind.type == divingSite) allowed = text == "scuba_diving";
        if (key == "scuba_diving:divespot" && kind.type == divingSite) allowed = text == "yes";
        if (key == "harbour") {
            constexpr std::string_view harbours[]{"yes", "ferry", "fishing", "marina", "naval", "container", "industrial"};
            allowed = std::ranges::find(harbours, text) != std::end(harbours);
        }
        if (key == "lock" || key == "boat" || key == "ship" || key == "tidal") {
            allowed = among(text, {"yes", "no", "designated", "permissive", "customers"});
        }
        if (key == "ele") allowed = kind.label == "peak" && measure(text).has_value();
        if (key == "depth" || key == "maxdraught") allowed = measure(text).has_value();
        if (kind.label == "bridge") {
            if (key == "bridge:name") allowed = true;
            if (key == "bridge") allowed = among(text, {"yes", "movable", "swing", "bascule", "lift", "viaduct", "suspension", "aqueduct"});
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

std::string calendarDate(std::string_view date, bool periodic) {
    using namespace std::chrono;
    if (periodic && !date.starts_with("--")) return {};
    auto part = periodic ? date.substr(2) : date;
    std::string compact = periodic ? "--" : "";
    if (!periodic) {
        if (part.size() < 4) return {};
        const auto y = number<unsigned>(part.substr(0, 4));
        if (!y || *y == 0) return {};
        compact += part.substr(0, 4);
        part.remove_prefix(4);
        if (part.empty()) return compact;
        if (part.starts_with('-')) part.remove_prefix(1);
    }
    if (part.size() < 2) return {};
    const auto m = number<unsigned>(part.substr(0, 2));
    if (!m || !month(*m).ok()) return {};
    compact += part.substr(0, 2);
    part.remove_prefix(2);
    if (part.empty()) return compact;
    if (part.starts_with('-')) part.remove_prefix(1);
    if (part.size() != 2) return {};
    const auto d = number<unsigned>(part);
    auto y = periodic ? 2000U : number<unsigned>(date.substr(0, 4)).value_or(0);
    if (!d || !(year(static_cast<int>(y)) / month(*m) / day(*d)).ok()) return {};
    return compact + std::string(part);
}

void normalizeService(ChartFeature& record, const GeoClass& kind, std::string_view mark, std::string_view category) {
    if (kind.type == "SmallCraftFacility") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"visitor_berth", 1}, {"nautical_club", 2}, {"boat_hoist", 3}, {"sailmaker", 4}, {"boatyard", 5},
            {"public_inn", 6}, {"restaurant", 7}, {"chandler", 8}, {"provisions", 9}, {"doctor", 10}, {"pharmacy", 11},
            {"water_tap", 12}, {"fuel_station", 13}, {"electricity", 14}, {"bottle_gas", 15}, {"showers", 16},
            {"launderette", 17}, {"toilets", 18}, {"post_box", 19}, {"telephone", 20}, {"refuse_bin", 21},
            {"car_park", 22}, {"boat_trailers_park", 23}, {"caravan_site", 24}, {"camping_site", 25},
            {"pump-out", 26}, {"pump_out", 26}, {"emergency_telephone", 27}, {"slipway", 28}, {"launching", 28},
            {"visitors_mooring", 29}, {"scrubbing_berth", 30}, {"picnic_area", 31},
        };
        if (mark.empty()) {
            if (kind.label == "marine-fuel") category = "fuel_station";
            else if (kind.label == "boatyard") category = "boatyard";
            else if (kind.label == "marine-supply") category = "chandler";
            else if (kind.label == "marine-sanitation") category = "pump-out";
            else if (kind.label == "slipway") category = "slipway";
        }
        codedAttribute(record, "categoryOfSmallCraftFacility", category, codes, true);
    }
    if (kind.type == "HarbourFacility") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"roro", 1}, {"ferry", 3}, {"fishing", 4}, {"marina", 5}, {"marina_no_facilities", 5},
            {"naval", 6}, {"tanker", 7}, {"passenger", 8}, {"shipyard", 9}, {"container", 10}, {"bulk", 11},
        };
        if (category.empty() && tag(record, "leisure") == "marina") category = "marina";
        if (mark.empty() && kind.label == "shipyard") category = "shipyard";
        if (mark.empty() && kind.label == "ferry-terminal") category = "ferry";
        codedAttribute(record, "categoryOfHarbourFacility", category, codes, true);
    }
}

void normalizeOrdinary(ChartFeature& record, const GeoClass& kind) {
    constexpr std::pair<std::string_view, std::int64_t> landmarkCategories[]{
        {"lighthouse", 17}, {"tower", 17}, {"chimney", 3}, {"mast", 7}, {"flagpole", 5}, {"monument", 9},
    };
    if (kind.type == "Landmark") {
        codedAttribute(record, "categoryOfLandmark", kind.label, landmarkCategories, true);
        if (kind.label == "church") record.attributes.push_back({"function", std::vector<std::int64_t>{20}});
    }
    if (kind.label == "water-tower") record.attributes.push_back({"categoryOfSiloTank", std::int64_t{4}});
    if (kind.label == "weir" || kind.label == "dam") {
        record.attributes.push_back({"categoryOfDam", std::int64_t{kind.label == "weir" ? 1 : 2}});
    }
    if (kind.label == "aerialway") record.attributes.push_back({"categoryOfConveyor", std::int64_t{1}});
    if (kind.label == "marine-military") record.attributes.push_back({"categoryOfRestrictedArea", std::vector<std::int64_t>{9}});
    if (among(kind.label, {"marine-reserve", "marine-military"}) &&
        (tag(record, "boat") == "no" || tag(record, "access") == "no")) {
        record.attributes.push_back({"restriction", std::vector<std::int64_t>{7}});
    }
}

void normalizeNautical(ChartFeature& record, std::string_view mark, const std::string& prefix) {
    const auto field = [&](std::string_view name) {
        const auto scoped = tag(record, prefix + std::string(name));
        return scoped.empty() ? tag(record, "seamark:" + std::string(name)) : scoped;
    };
    constexpr std::pair<std::string_view, std::int64_t> status[]{
        {"permanent", 1}, {"occasional", 2}, {"recommended", 3}, {"not_in_use", 4}, {"disused", 4},
        {"intermittent", 5}, {"reserved", 6}, {"temporary", 7}, {"private", 8}, {"mandatory", 9},
        {"extinguished", 11}, {"illuminated", 12}, {"historic", 13}, {"public", 14}, {"synchronised", 15},
        {"watched", 16}, {"unwatched", 17}, {"existence_doubtful", 18},
    };
    constexpr std::pair<std::string_view, std::int64_t> flow[]{
        {"inbound", 1}, {"outbound", 2}, {"one-way", 3}, {"two-way", 4},
    };
    constexpr std::pair<std::string_view, std::int64_t> conditions[]{
        {"construction", 1}, {"under_construction", 1}, {"ruined", 2}, {"reclamation", 3}, {"planned", 5},
    };
    constexpr std::pair<std::string_view, std::int64_t> restrictions[]{
        {"no_anchoring", 1}, {"restricted_anchoring", 2}, {"no_fishing", 3}, {"restricted_fishing", 4},
        {"no_trawling", 5}, {"restricted_trawling", 6}, {"no_entry", 7}, {"restricted_entry", 8},
        {"no_dredging", 9}, {"restricted_dredging", 10}, {"no_diving", 11}, {"restricted_diving", 12},
        {"no_wake", 13}, {"to_be_avoided", 14}, {"no_construction", 15},
    };
    codedAttribute(record, "status", field("status"), status, true);
    codedAttribute(record, "condition", field("condition"), conditions);
    codedAttribute(record, "restriction", field("restriction"), restrictions, true);
    codedAttribute(record, "trafficFlow", field("traffic_flow"), flow);
    auto bearing = field("orientation");
    if (bearing.empty()) bearing = field("direction");
    if (!explicitLight(mark)) decimalAttribute(record, "orientationValue", bearing, "°", 360);
    auto date = field("date_start");
    if (date.empty()) date = field("start_date");
    textAttribute(record, "fixedDateRange.dateStart", calendarDate(date, false));
    date = field("date_end");
    if (date.empty()) date = field("end_date");
    textAttribute(record, "fixedDateRange.dateEnd", calendarDate(date, false));
    textAttribute(record, "periodicDateRange.dateStart", calendarDate(field("period_start"), true));
    textAttribute(record, "periodicDateRange.dateEnd", calendarDate(field("period_end"), true));
    const auto category = field("category");
    if (mark == "restricted_area") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"offshore_safety", 1}, {"nature_reserve", 4}, {"bird_sanctuary", 5}, {"game_preserve", 6}, {"seal_sanctuary", 7},
            {"degaussing_range", 8}, {"military", 9}, {"historic_wreck", 10}, {"navigation_aid_safety", 12},
            {"minefield", 14}, {"swimming", 18}, {"waiting", 19}, {"research", 20}, {"dredging", 21},
            {"fish_sanctuary", 22}, {"ecological_reserve", 23}, {"no_wake", 24}, {"swinging", 25},
        };
        codedAttribute(record, "categoryOfRestrictedArea", category, codes, true);
    }
    if (mark.starts_with("separation_")) {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{{"imo", 1}, {"not_imo", 2}, {"non_imo", 2}};
        codedAttribute(record, "categoryOfTrafficSeparationScheme", category, codes);
    }
    if (mark == "ferry_route") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{{"free-moving", 1}, {"free_moving", 1}, {"cable", 2}, {"ice", 3}};
        codedAttribute(record, "categoryOfFerry", category, codes, true);
    }
    if (mark == "cable_submarine" || mark == "cable_area") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"power", 1}, {"transmission", 3}, {"telephone", 4}, {"telegraph", 5}, {"mooring", 6},
        };
        codedAttribute(record, "categoryOfCable", category, codes);
    }
    if (mark == "pipeline_submarine" || mark == "pipeline_area") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"outfall", 2}, {"intake", 3}, {"sewer", 4}, {"bubbler", 5}, {"supply", 6},
        };
        constexpr std::pair<std::string_view, std::int64_t> products[]{
            {"oil", 1}, {"gas", 2}, {"water", 3}, {"chemical", 7}, {"chemicals", 7}, {"drinking_water", 8}, {"lng", 18}, {"lpg", 19},
        };
        codedAttribute(record, "categoryOfPipelinePipe", category, codes, true);
        codedAttribute(record, "product", field("product"), products, true);
    }
    if (mark == "anchorage") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"unrestricted", 1}, {"deep_water", 2}, {"tanker", 3}, {"explosives", 4}, {"quarantine", 5},
            {"seaplane", 6}, {"small_craft", 7}, {"small_craft_mooring", 8}, {"24_hour", 9},
        };
        codedAttribute(record, "categoryOfAnchorage", category, codes, true);
    }
    if (mark == "crane") {
        constexpr std::pair<std::string_view, std::int64_t> codes[]{
            {"container", 2}, {"sheerlegs", 3}, {"travelling", 4}, {"a-frame", 5},
        };
        codedAttribute(record, "categoryOfCrane", category, codes);
    }
    if (mark == "rock" || mark == "wreck" || mark == "obstruction") {
        constexpr std::pair<std::string_view, std::int64_t> waterLevels[]{
            {"partly_submerged", 1}, {"dry", 2}, {"submerged", 3}, {"covers", 4}, {"awash", 5}, {"floods", 6},
        };
        codedAttribute(record, "waterLevelEffect", field("water_level"), waterLevels);
        if (mark == "wreck") {
            constexpr std::pair<std::string_view, std::int64_t> codes[]{
                {"non-dangerous", 1}, {"dangerous", 2}, {"distributed_remains", 3}, {"mast_showing", 4}, {"hull_showing", 5},
            };
            codedAttribute(record, "categoryOfWreck", category, codes);
        }
    }
}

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
    constexpr auto verticalClearance = "verticalClearanceFixed.verticalClearanceValue"sv;
    const auto heightBearing = among(kind.type, {"Bridge", "SpanOpening", "CableOverhead", "Conveyor", "PipelineOverhead",
                                                "River", "Canal", "Fairway", "LockBasin"});
    if (heightBearing && !featureAttribute(record.attributes, verticalClearance)) {
        auto clearance = tag(record, prefix + "clearance_height");
        if (clearance.empty()) clearance = tag(record, "maxheight:marine");
        if (clearance.empty() && among(kind.type, {"River", "Canal", "Fairway", "LockBasin"}) &&
            ordinaryWaterway(tag(record, "waterway"))) {
            clearance = tag(record, "maxheight");
        }
        decimalAttribute(record, verticalClearance, clearance);
    }
    if (kind.label == "peak") decimalAttribute(record, "elevation", tag(record, "ele"));
    if (mark.empty()) normalizeOrdinary(record, kind);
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
    normalizeService(record, kind, mark, tag(record, prefix + "category"));
    if (mark.empty() && !record.sourceType.starts_with("seamark:")) return;
    normalizeNautical(record, mark, prefix);
    if (mark.empty()) return;
    codedAttribute(record, "colour", tag(record, prefix + "colour"), colours, true);
    codedAttribute(record, "colourPattern", tag(record, prefix + "colour_pattern"), patterns, true);
    if (record.type == "Topmark") codedAttribute(record, "topmarkDaymarkShape", tag(record, prefix + "shape"), topmarkShapes);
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
    if (mark == "navigation_line" || mark == "recommended_track") {
        constexpr std::pair<std::string_view, std::int64_t> lineCategories[]{{"clearing", 1}, {"transit", 2}, {"leading", 3}};
        constexpr std::pair<std::string_view, std::int64_t> trackCategories[]{{"fixed_marks", 1}, {"no_fixed_marks", 2}};
        if (mark == "navigation_line") codedAttribute(record, "categoryOfNavigationLine", tag(record, prefix + "category"), lineCategories);
        else codedAttribute(record, "categoryOfRecommendedTrack", tag(record, prefix + "category"), trackCategories);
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
    auto system = tag(record, prefix + "system");
    if (system.empty()) system = tag(record, "seamark:system");
    codedAttribute(record, "marksNavigationalSystemOf", system, systems);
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

std::map<unsigned, std::string_view> lightIndices(const ChartFeature& record) {
    std::map<unsigned, std::string_view> indices;
    constexpr std::string_view lightPrefix = "seamark:light:";
    for (const auto& attribute : record.sourceAttributes) {
        auto code = std::string_view(attribute.code);
        if (!code.starts_with(lightPrefix)) continue;
        code.remove_prefix(lightPrefix.size());
        const auto split = code.find(':');
        const auto spelling = split == std::string_view::npos ? std::string_view{} : code.substr(0, split);
        if (split != std::string_view::npos && spelling.empty()) continue;
        if (const auto index = spelling.empty() ? std::optional{0U} : number<unsigned>(spelling)) {
            // The canonical spelling wins over its leading-zero aliases. All
            // spellings remain inspectable on the parent source object.
            const auto [slot, inserted] = indices.try_emplace(*index, spelling);
            if (!inserted && spelling.size() < slot->second.size()) slot->second = spelling;
        }
    }
    return indices;
}

void inheritOsmRevision(ChartFeature& child, const ChartFeature& parent) {
    for (const auto& source : parent.sourceAttributes) {
        if (source.code == "osmVersion" || source.code == "osmTimestamp") child.sourceAttributes.push_back(source);
    }
}

void publishObject(ChartFeature& parent, const OGRGeometry& geometry, const GeoClass& kind,
                   std::string_view mark, std::size_t workingBytes, const ChartRecordConsumer& consume) {
    const auto closedWater = tag(parent, "access") == "no" || tag(parent, "boat") == "no";
    const auto militaryWater = tag(parent, "landuse") == "military";
    if (geometry.getDimension() == 2 && parent.type != "RestrictedArea" && (closedWater || militaryWater) &&
        (kind.waterContext || parent.type == waterType)) {
        ChartFeature restriction;
        restriction.sourceId = parent.sourceId + ":restriction";
        restriction.sourceType = "osm:water-restriction";
        restriction.type = "RestrictedArea";
        restriction.conversion = "OpenSeaMap attributed water-area restriction";
        restriction.scaleMinimum = parent.scaleMinimum;
        if (closedWater) restriction.attributes.push_back({"restriction", std::vector<std::int64_t>{7}});
        if (militaryWater) restriction.attributes.push_back({"categoryOfRestrictedArea", std::vector<std::int64_t>{9}});
        for (const auto& source : parent.sourceAttributes) {
            if (among(source.code, {"access", "boat", "landuse"})) restriction.sourceAttributes.push_back(source);
        }
        inheritOsmRevision(restriction, parent);
        restriction.links.push_back({RecordKind::feature, parent.sourceType, parent.sourceId, "OpenSeaMapComponent", "water"});
        parent.links.push_back({RecordKind::feature, restriction.sourceType, restriction.sourceId, "OpenSeaMapComponent", "restriction"});
        geometryOf(restriction, geometry, workingBytes);
        consume(restriction);
    }
    auto lights = lightIndices(parent);
    if (explicitLight(mark)) {
        if (lights.empty()) lights.try_emplace(0);
        if (const auto standalone = lights.find(0); standalone != lights.end()) {
            lightAttributes(parent, parent, standalone->second, mark);
            lights.erase(standalone);
        } else {
            // Keep one stable, inspectable station for its numbered component links.
            parent.type = "OpenSeaMapLightStation";
        }
    }
    const auto topmark = parent.type != "Topmark" && !tag(parent, "seamark:topmark:shape").empty();
    const auto point = lights.empty() && !topmark ? nullptr : objectPoint(geometry);
    if (point) {
        for (const auto& [index, rawNumber] : lights) {
            const auto suffix = std::to_string(index);
            ChartFeature light;
            light.sourceId = parent.sourceId + ":light:" + suffix;
            light.sourceType = "seamark:light";
            light.conversion = parent.conversion;
            lightAttributes(light, parent, rawNumber, mark);
            const auto prefix = rawNumber.empty() ? std::string("seamark:light:") : "seamark:light:" + std::string(rawNumber) + ":";
            for (const auto& attribute : parent.sourceAttributes) {
                if (!attribute.code.starts_with(prefix)) continue;
                if (rawNumber.empty() && std::string_view(attribute.code).substr(prefix.size()).find(':') != std::string_view::npos) continue;
                light.sourceAttributes.push_back(attribute);
            }
            inheritOsmRevision(light, parent);
            normalizeNautical(light, "light", prefix);
            for (const auto& attribute : parent.attributes) {
                if ((attribute.code == "status" || attribute.code.starts_with("fixedDateRange.") ||
                     attribute.code.starts_with("periodicDateRange.")) && !featureAttribute(light.attributes, attribute.code)) {
                    light.attributes.push_back(attribute);
                }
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
            inheritOsmRevision(component, parent);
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
    void integer(int field, std::int64_t value) { sqliteCheck(database_, sqlite3_bind_int64(statement_, field, value)); }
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
    std::int64_t integer(int field) const { return sqlite3_column_int64(statement_, field); }
    std::span<const std::uint8_t> bytes(int field) const {
        return {static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, field)),
                static_cast<std::size_t>(sqlite3_column_bytes(statement_, field))};
    }

private:
    sqlite3* database_;
    sqlite3_stmt* statement_{};
};

struct DegreeMetres {
    double x;
    double y;
};

DegreeMetres degreeMetres(double latitude) {
    // The local WGS 84 radii of curvature keep east-west distances accurate
    // even in Finland, where one degree of longitude is only about 55 km.
    constexpr auto radians = std::numbers::pi / 180.;
    constexpr double equatorialRadius = 6378137.;
    constexpr double eccentricitySquared = .0066943799901413165;
    const auto phi = std::clamp(latitude, -85., 85.) * radians;
    const auto sine = std::sin(phi);
    const auto curvature = 1 - eccentricitySquared * sine * sine;
    const auto radius = equatorialRadius / std::sqrt(curvature);
    return {radians * radius * std::cos(phi), radians * radius * (1 - eccentricitySquared) / curvature};
}

class ShorelineCoordinates final : public OGRCoordinateTransformation {
public:
    explicit ShorelineCoordinates(const FeatureBounds& bounds) : longitude_((bounds.minX + bounds.maxX) / 2),
        latitude_((bounds.minY + bounds.maxY) / 2), scale_(degreeMetres(latitude_)) {}

    const OGRSpatialReference* GetSourceCS() const override { return nullptr; }
    const OGRSpatialReference* GetTargetCS() const override { return nullptr; }
    OGRCoordinateTransformation* Clone() const override { return new ShorelineCoordinates(*this); }
    OGRCoordinateTransformation* GetInverse() const override {
        auto* copy = new ShorelineCoordinates(*this);
        copy->inverse_ = !inverse_;
        return copy;
    }

#if GDAL_VERSION_NUM >= GDAL_COMPUTE_VERSION(3, 9, 0)
    int Transform(std::size_t count, double* x, double* y, double*, double*, int* success) override {
#else
    int Transform(int count, double* x, double* y, double*, double*, int* success) override {
#endif
        for (decltype(count) index{}; index < count; ++index) {
            if (inverse_) {
                x[index] = x[index] / scale_.x + longitude_;
                y[index] = y[index] / scale_.y + latitude_;
            } else {
                x[index] = (x[index] - longitude_) * scale_.x;
                y[index] = (y[index] - latitude_) * scale_.y;
            }
            if (success) success[index] = TRUE;
        }
        return TRUE;
    }

private:
    double longitude_;
    double latitude_;
    DegreeMetres scale_;
    bool inverse_{};
};

bool compactBuilding(const OGRGeometry& geometry) {
    OGREnvelope bounds{};
    geometry.getEnvelope(&bounds);
    const auto scale = degreeMetres((bounds.MinY + bounds.MaxY) / 2);
    if ((bounds.MaxX - bounds.MinX) * scale.x > 180 || (bounds.MaxY - bounds.MinY) * scale.y > 180) return false;
    const auto area = OGR_G_Area(OGRGeometry::ToHandle(const_cast<OGRGeometry*>(&geometry))) * scale.x * scale.y;
    return area >= 8 && area <= 15000;
}

constexpr double contextTilesPerDegree = 100.;
constexpr std::int64_t longitudeTiles = 36000;

std::int64_t shorelineTile(const FeatureBounds& bounds) {
    const auto x = static_cast<std::int64_t>(std::floor(((bounds.minX + bounds.maxX) / 2 + 180) * contextTilesPerDegree));
    const auto y = static_cast<std::int64_t>(std::floor(((bounds.minY + bounds.maxY) / 2 + 90) * contextTilesPerDegree));
    return 1 + y * longitudeTiles + std::min(x, longitudeTiles - 1);
}

FeatureBounds shorelineTileBounds(std::int64_t tile) {
    const auto longitude = (tile - 1) % longitudeTiles / contextTilesPerDegree - 180;
    const auto latitude = (tile - 1) / longitudeTiles / contextTilesPerDegree - 90;
    return {longitude - .005, latitude - .005, longitude + .015, latitude + .015};
}

bool contains(const FeatureBounds& outer, const FeatureBounds& inner) {
    return inner.minX >= outer.minX && inner.maxX <= outer.maxX && inner.minY >= outer.minY && inner.maxY <= outer.maxY;
}

FeatureBounds shorelineLookup(const FeatureBounds& bounds) {
    const auto scale = degreeMetres(std::max(std::abs(bounds.minY), std::abs(bounds.maxY)) + .01);
    const auto x = (shorelineMetres + 1) / scale.x;
    const auto y = (shorelineMetres + 1) / scale.y;
    return {bounds.minX - x, bounds.minY - y, bounds.maxX + x, bounds.maxY + y};
}

OGRPolygon rectangle(const FeatureBounds& bounds) {
    OGRLinearRing ring;
    ring.addPoint(bounds.minX, bounds.minY);
    ring.addPoint(bounds.maxX, bounds.minY);
    ring.addPoint(bounds.maxX, bounds.maxY);
    ring.addPoint(bounds.minX, bounds.maxY);
    ring.closeRings();
    OGRPolygon polygon;
    polygon.addRing(&ring);
    return polygon;
}

template<class Collection>
void collectParts(const OGRGeometry& geometry, OGRwkbGeometryType primitive, Collection& output) {
    if (geometry.IsEmpty()) return;
    const auto type = wkbFlatten(geometry.getGeometryType());
    if (type == primitive) {
        if (output.addGeometry(&geometry) != OGRERR_NONE) throw std::runtime_error("Cannot build OpenSeaMap shoreline context");
    } else if (type == wkbMultiPolygon || type == wkbMultiLineString || type == wkbGeometryCollection) {
        for (const auto* part : *geometry.toGeometryCollection()) collectParts(*part, primitive, output);
    }
}

struct ShorelineMask {
    ShorelineCoordinates coordinates;
    std::unique_ptr<OGRGeometry> dryBand;
    std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)>
        prepared{nullptr, OGRDestroyPreparedGeometry};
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
            "CREATE TABLE water(id INTEGER PRIMARY KEY, geom BLOB NOT NULL, shore INTEGER NOT NULL,"
            " wet INTEGER NOT NULL, supplemental INTEGER NOT NULL);"
            "CREATE VIRTUAL TABLE water_extent USING rtree(id,min_x,max_x,min_y,max_y);"
            "CREATE TABLE pending(id TEXT PRIMARY KEY, source_type TEXT NOT NULL, type TEXT NOT NULL,"
            " class TEXT NOT NULL, distance REAL NOT NULL, model BLOB NOT NULL, geom BLOB NOT NULL);"
            "CREATE TABLE shoreline(tile INTEGER NOT NULL, osm_id INTEGER NOT NULL, building INTEGER NOT NULL,"
            " version INTEGER NOT NULL, stamp TEXT NOT NULL, west REAL NOT NULL, south REAL NOT NULL,"
            " east REAL NOT NULL, north REAL NOT NULL, geom BLOB NOT NULL);"
            "CREATE INDEX shoreline_tile ON shoreline(tile); BEGIN;");
        storeWater_ = std::make_unique<Statement>(database, "INSERT INTO water(geom,shore,wet,supplemental) VALUES(?1,?2,?3,?4)");
        storeExtent_ = std::make_unique<Statement>(database,
            "INSERT INTO water_extent VALUES(last_insert_rowid(),?1,?2,?3,?4)");
        storePending_ = std::make_unique<Statement>(database, "INSERT OR IGNORE INTO pending VALUES(?1,?2,?3,?4,?5,?6,?7)");
        storeShoreline_ = std::make_unique<Statement>(database, "INSERT INTO shoreline VALUES(?1,?2,?3,?4,?5,?6,?7,?8,?9,?10)");
        fetchWater_ = std::make_unique<Statement>(database,
            "SELECT geom FROM water_extent e JOIN water USING(id)"
            " WHERE e.max_x>=?1 AND e.min_x<=?2 AND e.max_y>=?3 AND e.min_y<=?4 AND supplemental=0");
        fetchShore_ = std::make_unique<Statement>(database,
            "SELECT geom FROM water_extent e JOIN water USING(id)"
            " WHERE e.max_x>=?1 AND e.min_x<=?2 AND e.max_y>=?3 AND e.min_y<=?4 AND shore=1");
        fetchWet_ = std::make_unique<Statement>(database,
            "SELECT geom FROM water_extent e JOIN water USING(id)"
            " WHERE e.max_x>=?1 AND e.min_x<=?2 AND e.max_y>=?3 AND e.min_y<=?4 AND wet=1 AND supplemental=?5");
    }

    void water(const ChartFeature& record, bool shoreline, bool wet = false, bool supplemental = false) {
        storeWater_->bytes(1, record.geometry);
        storeWater_->integer(2, shoreline);
        storeWater_->integer(3, wet);
        storeWater_->integer(4, supplemental);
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

    void shoreline(const ChartFeature& record, std::int64_t sourceId, std::int64_t version, const std::string& timestamp) {
        const auto& extent = *record.bounds;
        storeShoreline_->integer(1, shorelineTile(extent));
        storeShoreline_->integer(2, sourceId);
        storeShoreline_->integer(3, record.type == shorelineBuilding);
        storeShoreline_->integer(4, version);
        storeShoreline_->text(5, timestamp);
        storeShoreline_->real(6, extent.minX);
        storeShoreline_->real(7, extent.minY);
        storeShoreline_->real(8, extent.maxX);
        storeShoreline_->real(9, extent.maxY);
        storeShoreline_->bytes(10, record.geometry);
        storeShoreline_->execute();
    }

    void ready() { sql("COMMIT"); }

    void visit(const std::function<void(ChartFeature&, const OGRGeometry&, const GeoClass&, bool)>& use,
               std::size_t workingBytes, std::stop_token stop) {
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
            if (distance == withinWetSurface) {
                const auto clipped = clipToWater(*record.bounds, *part, workingBytes, stop);
                if (clipped) geometryOf(record, *clipped, workingBytes);
                use(record, clipped ? *clipped : *part, kind, clipped != nullptr);
                continue;
            }
            const auto close = nearWater(record, *part, distance, stop);
            use(record, *part, kind, close);
        }
    }

    void visitShoreline(const std::function<void(std::string_view, bool)>& count, const ChartRecordConsumer& use,
                        std::size_t workingBytes, std::stop_token stop) {
        Statement rows(database_.get(), "SELECT * FROM shoreline ORDER BY tile,rowid");
        std::int64_t lastTile{};
        std::optional<ShorelineMask> lastMask;
        while (rows.row()) {
            checkStop(stop);
            const auto tile = rows.integer(0);
            const auto building = rows.integer(2) != 0;
            const auto label = building ? "shoreline-building"sv : "shoreline-road"sv;
            const FeatureBounds bounds{rows.real(5), rows.real(6), rows.real(7), rows.real(8)};
            const auto tileBounds = shorelineTileBounds(tile);
            const auto fitsTile = contains(tileBounds, bounds);
            if (fitsTile && lastTile != tile) {
                lastMask.reset();
                lastMask = buildShorelineMask(tileBounds, workingBytes, stop);
                lastTile = tile;
            }
            if (fitsTile && lastMask && (!lastMask->dryBand || lastMask->dryBand->IsEmpty())) {
                count(label, false);
                continue;
            }
            const auto bytes = rows.bytes(9);
            const auto geometry = readGeometry(bytes);
            OGRMultiLineString streets;
            const auto retained = fitsTile && lastMask ? applyShorelineMask(streets, *geometry, *lastMask, building) :
                clipShoreline(streets, *geometry, bounds, building, workingBytes, stop);
            if (!retained) {
                count(label, false);
                continue;
            }
            ChartFeature record;
            const auto osmId = rows.integer(1);
            record.sourceId = osmId < 0 ? "openseamap:relation:" + std::to_string(-osmId) : "openseamap:way:" + std::to_string(osmId);
            record.sourceType = "osm:" + std::string(label);
            record.type = building ? shorelineBuilding : shorelineRoad;
            record.conversion = "OpenSeaMap shoreline context";
            record.scaleMinimum = 15000;
            const auto version = rows.integer(3);
            if (version > 0) record.sourceAttributes.push_back({"osmVersion", version});
            auto timestamp = rows.text(4);
            if (!timestamp.empty()) record.sourceAttributes.push_back({"osmTimestamp", std::move(timestamp)});
            if (building) {
                record.bounds = bounds;
                record.geometry.assign(bytes.begin(), bytes.end());
            } else {
                geometryOf(record, streets, workingBytes);
            }
            use(record);
            count(label, true);
        }
    }

private:
    void sql(const char* statement) { sqliteCheck(database_.get(), sqlite3_exec(database_.get(), statement, nullptr, nullptr, nullptr)); }

    static void selectWater(Statement& query, const FeatureBounds& bounds) {
        query.real(1, bounds.minX);
        query.real(2, bounds.maxX);
        query.real(3, bounds.minY);
        query.real(4, bounds.maxY);
    }

    std::unique_ptr<OGRGeometry> clipToWater(const FeatureBounds& bounds, const OGRGeometry& subject,
                                            std::size_t workingBytes, std::stop_token stop) {
        const auto dimension = subject.getDimension();
        std::unique_ptr<OGRGeometry> clipped;
        for (const bool supplemental : {false, true}) {
            selectWater(*fetchWet_, bounds);
            fetchWet_->integer(5, supplemental);
            while (fetchWet_->row()) {
                checkStop(stop);
                const auto water = readGeometry(fetchWet_->bytes(0));
                std::unique_ptr<OGRGeometry> sameDimension;
                if (water->Contains(&subject)) {
                    fetchWet_->reset();
                    return std::unique_ptr<OGRGeometry>(subject.clone());
                }
                std::unique_ptr<OGRGeometry> piece(subject.Intersection(water.get()));
                if (!piece) throw std::runtime_error("Cannot clip OpenSeaMap object to mapped water");
                if (piece->IsEmpty() || piece->getDimension() != dimension) continue;
                if (dimension == 1) {
                    const std::unique_ptr<OGRGeometry> boundary(water->Boundary());
                    if (!boundary) throw std::runtime_error("Cannot read OpenSeaMap water boundary");
                    piece.reset(piece->Difference(boundary.get()));
                    if (!piece) throw std::runtime_error("Cannot exclude an OpenSeaMap water-boundary-only crossing");
                    auto lines = std::make_unique<OGRMultiLineString>();
                    collectParts(*piece, wkbLineString, *lines);
                    sameDimension = std::move(lines);
                } else {
                    auto polygons = std::make_unique<OGRMultiPolygon>();
                    collectParts(*piece, wkbPolygon, *polygons);
                    sameDimension = std::move(polygons);
                }
                if (sameDimension->IsEmpty()) continue;
                if (clipped) {
                    clipped.reset(clipped->Union(sameDimension.get()));
                    if (!clipped) throw std::runtime_error("Cannot combine OpenSeaMap waterborne geometry");
                } else {
                    clipped = std::move(sameDimension);
                }
                if (clipped->WkbSize() > workingBytes / 16) {
                    throw ResourcePressure("An OpenSeaMap water crossing exceeds the ingestion memory budget");
                }
            }
            fetchWet_->reset();
        }
        return clipped;
    }

    std::optional<ShorelineMask> buildShorelineMask(const FeatureBounds& bounds, std::size_t workingBytes,
                                                   std::stop_token stop) {
        const auto lookup = shorelineLookup(bounds);
        const auto window = rectangle(lookup);
        ShorelineMask mask{ShorelineCoordinates(bounds), {}};
        OGRMultiLineString lines;
        OGRMultiPolygon water;
        fetchShore_->real(1, lookup.minX);
        fetchShore_->real(2, lookup.maxX);
        fetchShore_->real(3, lookup.minY);
        fetchShore_->real(4, lookup.maxY);
        while (fetchShore_->row()) {
            checkStop(stop);
            const auto geometry = readGeometry(fetchShore_->bytes(0));
            auto edge = geometry->getDimension() == 2 ? std::unique_ptr<OGRGeometry>(geometry->Boundary()) : nullptr;
            if (!edge && geometry->getDimension() == 2) throw std::runtime_error("Cannot read OpenSeaMap water boundary");
            std::unique_ptr<OGRGeometry> edgePart((edge ? *edge : *geometry).Intersection(&window));
            if (!edgePart || edgePart->transform(&mask.coordinates) != OGRERR_NONE) {
                throw std::runtime_error("Cannot clip OpenSeaMap shoreline boundary");
            }
            collectParts(*edgePart, wkbLineString, lines);
            if (edge) {
                std::unique_ptr<OGRGeometry> waterPart(geometry->Intersection(&window));
                if (!waterPart || waterPart->transform(&mask.coordinates) != OGRERR_NONE) {
                    throw std::runtime_error("Cannot clip OpenSeaMap shoreline water");
                }
                collectParts(*waterPart, wkbPolygon, water);
            }
            if (lines.WkbSize() + water.WkbSize() > workingBytes / 16) {
                fetchShore_->reset();
                return std::nullopt;
            }
        }
        fetchShore_->reset();
        if (lines.IsEmpty()) return mask;
        mask.dryBand.reset(lines.Buffer(shorelineMetres, 12));
        if (!mask.dryBand) throw std::runtime_error("Cannot buffer OpenSeaMap shoreline boundary");
        if (!water.IsEmpty()) {
            const std::unique_ptr<OGRGeometry> wet(water.UnionCascaded());
            if (!wet) throw std::runtime_error("Cannot combine OpenSeaMap shoreline water areas");
            mask.dryBand.reset(mask.dryBand->Difference(wet.get()));
            if (!mask.dryBand) throw std::runtime_error("Cannot subtract OpenSeaMap shoreline water areas");
        }
        if (!mask.dryBand->IsEmpty()) mask.prepared.reset(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(mask.dryBand.get())));
        return mask;
    }

    static bool applyShorelineMask(OGRMultiLineString& streets, const OGRGeometry& geometry, ShorelineMask& mask,
                                   bool building) {
        if (!mask.dryBand || mask.dryBand->IsEmpty()) return false;
        std::unique_ptr<OGRGeometry> metric(geometry.clone());
        if (metric->transform(&mask.coordinates) != OGRERR_NONE) {
            throw std::runtime_error("Cannot project OpenSeaMap shoreline context");
        }
        const auto intersects = mask.prepared ? OGRPreparedGeometryIntersects(mask.prepared.get(), OGRGeometry::ToHandle(metric.get())) :
                                               metric->Intersects(mask.dryBand.get());
        if (!intersects) return false;
        if (building) return geometry.IsValid();
        std::unique_ptr<OGRGeometry> clipped(metric->Intersection(mask.dryBand.get()));
        if (!clipped) throw std::runtime_error("Cannot clip OpenSeaMap street to shoreline");
        const std::unique_ptr<OGRCoordinateTransformation> wgs84(mask.coordinates.GetInverse());
        if (clipped->transform(wgs84.get()) != OGRERR_NONE) throw std::runtime_error("Cannot restore OpenSeaMap street coordinates");
        const auto before = streets.getNumGeometries();
        collectParts(*clipped, wkbLineString, streets);
        return streets.getNumGeometries() > before;
    }

    bool clipShoreline(OGRMultiLineString& streets, const OGRGeometry& geometry, const FeatureBounds& bounds,
                       bool building, std::size_t workingBytes, std::stop_token stop) {
        if (auto mask = buildShorelineMask(bounds, workingBytes, stop)) {
            return applyShorelineMask(streets, geometry, *mask, building);
        }
        if (building && !geometry.IsValid()) return false;

        // Long ways can cross a large window without following its shoreline.
        // Clip the way before querying each half. The mask's lookup still adds
        // the full shoreline distance beyond each clipped segment.
        const auto scale = degreeMetres(std::midpoint(bounds.minY, bounds.maxY));
        const auto width = (bounds.maxX - bounds.minX) * scale.x;
        const auto height = (bounds.maxY - bounds.minY) * scale.y;
        if (std::max(width, height) <= shorelineMetres) {
            throw ResourcePressure("An OpenSeaMap shoreline window exceeds the ingestion memory budget");
        }
        auto first = bounds;
        auto second = bounds;
        OGRLineString seam;
        // A horizontal or vertical street still needs a nondegenerate crop polygon.
        constexpr double padding = 1e-8;
        if (width >= height) {
            first.maxX = second.minX = std::midpoint(bounds.minX, bounds.maxX);
            first.minY = second.minY = bounds.minY - padding;
            first.maxY = second.maxY = bounds.maxY + padding;
            seam.addPoint(first.maxX, first.minY);
            seam.addPoint(first.maxX, first.maxY);
        } else {
            first.maxY = second.minY = std::midpoint(bounds.minY, bounds.maxY);
            first.minX = second.minX = bounds.minX - padding;
            first.maxX = second.maxX = bounds.maxX + padding;
            seam.addPoint(first.minX, first.maxY);
            seam.addPoint(first.maxX, first.maxY);
        }
        bool retained = false;
        for (const auto& half : {first, second}) {
            checkStop(stop);
            const auto window = rectangle(half);
            std::unique_ptr<OGRGeometry> piece(geometry.Intersection(&window));
            if (piece && !building && retained) piece.reset(piece->Difference(&seam));
            if (!piece) throw std::runtime_error("Cannot split OpenSeaMap shoreline context");
            if (piece->IsEmpty() || piece->getDimension() != geometry.getDimension()) continue;
            OGREnvelope extent{};
            piece->getEnvelope(&extent);
            const auto kept = clipShoreline(streets, *piece, {extent.MinX, extent.MinY, extent.MaxX, extent.MaxY},
                                            building, workingBytes, stop);
            if (building && kept) return true;
            retained |= kept;
            if (streets.WkbSize() > workingBytes / 8) {
                throw ResourcePressure("An OpenSeaMap shoreline street exceeds the ingestion memory budget");
            }
        }
        return retained;
    }

    bool nearWater(const ChartFeature& record, const OGRGeometry& geometry, double distance, std::stop_token stop) {
        const auto& bounds = *record.bounds;
        const auto yMargin = std::max(0., distance) / 110000.;
        const auto maxLatitude = std::max(std::abs(bounds.minY), std::abs(bounds.maxY)) + yMargin;
        const auto xMargin = std::max(0., distance) / degreeMetres(maxLatitude).x;
        const FeatureBounds search{bounds.minX - xMargin, bounds.minY - yMargin, bounds.maxX + xMargin, bounds.maxY + yMargin};
        ShorelineCoordinates local(bounds);
        std::unique_ptr<OGRGeometry> subject;
        const auto matches = [&](Statement& query) {
            bool close{};
            while (query.row()) {
                checkStop(stop);
                const auto water = readGeometry(query.bytes(0));
                close = geometry.Intersects(water.get());
                if (close) break;
                if (distance == crossingWater) continue;
                if (!subject) {
                    subject.reset(geometry.clone());
                    if (subject->transform(&local) != OGRERR_NONE) throw std::runtime_error("Cannot project OpenSeaMap proximity subject");
                }
                if (water->transform(&local) != OGRERR_NONE) throw std::runtime_error("Cannot project OpenSeaMap proximity water geometry");
                if (const auto separation = subject->Distance(water.get()); separation >= 0 && separation <= distance) {
                    close = true;
                    break;
                }
            }
            query.reset();
            return close;
        };
        selectWater(*fetchWater_, search);
        if (matches(*fetchWater_)) return true;
        // Local nautical facilities and structure crossings can use marine context.
        // Distant settlement scans still use the original OSM coastline/water index.
        if (distance > 1000.) return false;
        selectWater(*fetchWet_, search);
        fetchWet_->integer(5, true);
        return matches(*fetchWet_);
    }

    StagedFile file_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr, sqlite3_close};
    std::unique_ptr<Statement> storeWater_, storeExtent_, storePending_, storeShoreline_, fetchWater_, fetchShore_, fetchWet_;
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

class OsmTagLimitCheck {
public:
#if GDAL_VERSION_NUM < GDAL_COMPUTE_VERSION(3, 10, 0)
    OsmTagLimitCheck() {
        CPLPushErrorHandlerEx([](CPLErr severity, CPLErrorNum code, const char* message) {
            if (severity == CE_Debug) {
                if (std::string_view(message).find("all_tags/other_tags field truncated") != std::string_view::npos) {
                    static_cast<OsmTagLimitCheck*>(CPLGetErrorHandlerUserData())->truncated_ = true;
                }
            } else {
                CPLDefaultErrorHandler(severity, code, message);
            }
        }, this);
        CPLSetCurrentErrorHandlerCatchDebug(TRUE);
    }
    ~OsmTagLimitCheck() { CPLPopErrorHandler(); }
    OsmTagLimitCheck(const OsmTagLimitCheck&) = delete;
    OsmTagLimitCheck& operator=(const OsmTagLimitCheck&) = delete;

    void check() const {
        if (truncated_) throw std::runtime_error("GDAL truncated OpenSeaMap source tags; use a newer GDAL OSM reader");
    }

private:
    // Older OSM readers emit this diagnostic only through debug output. The
    // handler is scoped to this reader and does not print the debug traffic.
    GdalThreadOption debug_{"CPL_DEBUG", "OSM"};
    bool truncated_{};
#else
    void check() const {}
#endif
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
    if (dimension != 1 && (mark == "navigation_line" || mark == "recommended_track")) type = fallbackType;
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
        if (openingBridge(tags) || std::ranges::find(openings, category) != std::end(openings)) type = "SpanOpening";
    }
    auto system = value(tags, "seamark:" + std::string(mark) + ":system");
    if (system.empty()) system = value(tags, "seamark:system");
    if ((mark.starts_with("buoy_") || mark.starts_with("beacon_")) && !system.empty() && system != "iala-a" && system != "iala-b") {
        type = fallbackType;
    }
    const auto label = seamarkType(mark) == fallbackType ? "unknown-seamark"sv : mark;
    return GeoClass{type, label, geographic ? geographic->scale : 0., 0., geographic && geographic->waterContext};
}

void writeOsmConfig(const fs::path& path) {
    std::ofstream stream;
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    stream.open(path);
    // Older GDAL releases expect these keys before the first named section.
#if GDAL_VERSION_NUM >= GDAL_COMPUTE_VERSION(3, 10, 0)
    stream << "[general]\n";
#endif
    stream << "closed_ways_are_polygons=building,natural=water,natural=bay,natural=strait,natural=reef,natural=shoal,natural=bare_rock,"
              "natural=wetland,natural=mud,natural=sand,natural=shingle,natural=beach,historic=wreck,"
              "landuse=reservoir,landuse=harbour,landuse=military,industrial=port,boundary=protected_area,waterway=riverbank,waterway=dock,"
              "leisure=marina,harbour,man_made=breakwater,man_made=pier,man_made=bridge,man_made=offshore_platform\n"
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
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) if (!supportedTopology(*part)) return false;
        return true;
    default:
        return false;
    }
}

std::unique_ptr<OGRPolygon> explicitlyClosedArea(const Tags& tags, const OGRGeometry& geometry) {
    if (wkbFlatten(geometry.getGeometryType()) != wkbLineString || value(tags, "area") == "no") return {};
    const auto place = value(tags, "place");
    const auto mark = value(tags, "seamark:type");
    constexpr std::string_view areas[]{"anchorage", "harbour_basin", "lock_basin", "fairway", "restricted_area", "caution_area",
        "precautionary_area", "separation_lane", "separation_zone", "separation_crossing", "separation_roundabout",
        "inshore_traffic_zone", "cable_area", "pipeline_area", "sea_area", "dry_dock", "floating_dock"};
    if (place != "island" && place != "islet" && std::ranges::find(areas, mark) == std::end(areas)) return {};
    const auto* line = geometry.toLineString();
    if (line->getNumPoints() < 4 || !line->get_IsClosed()) return {};
    // GDAL removes standalone area ways reused as outer relation members.
    // Interpret these independently tagged, already closed shapes after reading.
    OGRLinearRing ring;
    ring.addSubLineString(line, 0, line->getNumPoints() - 1);
    auto island = std::make_unique<OGRPolygon>();
    island->addRing(&ring);
    return island;
}

void sourceRecord(OGRFeature& row, std::string_view layer, std::size_t workingBytes, WaterContext& context,
                  DecoderCounts& counts, const ChartRecordConsumer& consume) {
    const auto data = std::string_view(row.GetFieldAsString("all_tags"));
    if (data.size() > workingBytes / 16) throw ResourcePressure("OpenSeaMap attributes exceed the ingestion memory budget");
    const auto tags = readTags(data);
    const auto* geometry = row.GetGeometryRef();
    if (tags.empty()) return; // Untagged GDAL dependency records do not become chart objects.
    if (layer == "multipolygons" && tags.size() == 255) {
        // GDAL's area-way index packs its tag count into one byte. At its
        // limit it need not report append overflow; do not stage an ambiguous row.
        throw std::runtime_error("OpenSeaMap area reaches the GDAL OSM tag-count limit");
    }
    const auto mark = value(tags, "seamark:type");
    const auto marked = std::ranges::any_of(tags, [](const auto& tag) { return tag.first.starts_with("seamark:"); });
    const auto closedArea = geometry ? explicitlyClosedArea(tags, *geometry) : nullptr;
    if (closedArea) geometry = closedArea.get();
    std::optional<GeoClass> kind;
    if (geometry && !geometry->IsEmpty() && supportedTopology(*geometry)) {
        const auto dimension = geometry->getDimension();
        kind = classify(tags, dimension, mark);
        if (marked && (!kind || (mark.empty() && kind->waterDistanceM != 0))) kind = GeoClass{fallbackType, "untyped-seamark"};
        if (!kind) kind = shorelineContext(tags, dimension);
        if (kind && kind->type == shorelineBuilding && !compactBuilding(*geometry)) kind = {};
    }
    if (!kind) {
        ++counts.byClass[std::string(discardedClass(tags))].discarded;
        counts.discardedAttributes += tags.size();
        return;
    }
    if (geometry->WkbSize() > workingBytes / 8) throw ResourcePressure("An OpenSeaMap geometry exceeds the ingestion memory budget");
    const auto contextOnly = isShorelineContext(kind->type);
    if (!contextOnly && geometry->getDimension() == 2 && !geometry->IsValid()) {
        ++counts.byClass["invalid-polygon"].discarded;
        counts.discardedAttributes += tags.size();
        return;
    }
    const auto polygonWay = layer == "multipolygons" && *row.GetFieldAsString("osm_way_id");
    const auto id = number<std::int64_t>(row.GetFieldAsString(polygonWay ? "osm_way_id" : "osm_id"));
    if (!id || *id <= 0) throw std::runtime_error("OpenSeaMap features require a stable positive OSM identifier");
    const auto element = elementType(layer, polygonWay);
    ChartFeature record;
    record.sourceId = "openseamap:" + std::string(element) + ":" + std::to_string(*id);
    record.type = kind->type;
    const auto version = number<std::int64_t>(row.GetFieldAsString("osm_version")).value_or(0);
    auto timestamp = std::string(row.GetFieldAsString("osm_timestamp"));
    if (timestamp.starts_with("1970/01/01")) timestamp.clear();
    if (contextOnly) {
        counts.discardedAttributes += tags.size();
        geometryOf(record, *geometry, workingBytes);
        context.shoreline(record, element == "relation" ? -*id : *id, version, timestamp);
        return;
    }
    if (marked) {
        record.sourceType = mark.empty() ? "seamark:untyped" : mark.size() <= 128 ? "seamark:" + std::string(mark) : "seamark:unknown";
    } else {
        record.sourceType = "osm:" + std::string(kind->label);
    }
    record.conversion = "OpenSeaMap community feature";
    record.scaleMinimum = kind->scale;
    record.sourceAttributes = filtered(tags, *kind, counts.discardedAttributes);
    counts.retainedAttributes += record.sourceAttributes.size();
    if (version > 0) record.sourceAttributes.push_back({"osmVersion", version});
    if (!timestamp.empty()) record.sourceAttributes.push_back({"osmTimestamp", timestamp});
    normalize(record, *kind, mark);
    if ((record.type == "LateralBuoy" || record.type == "LateralBeacon") &&
        !featureAttribute(record.attributes, "categoryOfLateralMark")) record.type = fallbackType;
    if ((record.type == "CardinalBuoy" || record.type == "CardinalBeacon") &&
        !featureAttribute(record.attributes, "categoryOfCardinalMark")) record.type = fallbackType;
    geometryOf(record, *geometry, workingBytes);
    const auto natural = value(tags, "natural");
    if (natural == "coastline" && record.type == "LandArea") {
        // GDAL classifies a closed coastline tagged place=island/islet as a
        // land polygon. Its ring still delineates a mapped shoreline.
        const std::unique_ptr<OGRGeometry> boundary(geometry->Boundary());
        if (!boundary) throw std::runtime_error("Cannot read OpenSeaMap island coastline");
        ChartFeature shore;
        shore.sourceId = record.sourceId;
        geometryOf(shore, *boundary, workingBytes);
        context.water(shore, true);
    } else if (kind->waterContext) {
        const auto geometryType = wkbFlatten(geometry->getGeometryType());
        const auto wet = ordinaryWaterArea(tags) && kind->type != "Fairway" &&
                         (geometryType == wkbPolygon || geometryType == wkbMultiPolygon);
        context.water(record, record.type == "Coastline" || wet, wet);
    }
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
                      std::stop_token stop, const ChartRecordConsumer& consume, std::uintmax_t temporaryDiskBytes,
                      const ChartRecordReplay& supplementalWater) {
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
    const OsmTagLimitCheck tagLimit;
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
    for (;;) {
        checkStop(stop);
        OGRLayer* layer{};
        CPLErrorReset();
        const OgrFeature row(source->GetNextFeature(&layer, nullptr, ScratchBudget::progress, &budget), OGRFeature::DestroyFeature);
        tagLimit.check();
        if (budget.failure) std::rethrow_exception(budget.failure);
        if (CPLGetLastErrorType() >= CE_Failure) throw std::runtime_error("OpenSeaMap source decode failed: " + std::string(CPLGetLastErrorMsg()));
        if (!row) break;
        if (!layer) throw std::runtime_error("OpenSeaMap decoder did not report the source layer");
        sourceRecord(*row, layer->GetName(), workingBytes, context, counts, consume);
        budget.check();
    }
    budget.check(true);
    source.reset();
    if (supplementalWater) {
        supplementalWater([&](const ChartFeature& water) {
            budget.check();
            if (water.bounds && !water.geometry.empty()) context.water(water, false, true, true);
            budget.check();
        });
    }
    budget.check(true);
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
    }, workingBytes, stop);
    context.visitShoreline([&](std::string_view label, bool retained) {
        auto& count = counts.byClass[std::string(label)];
        if (retained) ++count.retained;
        else ++count.discarded;
        budget.check();
    }, consume, workingBytes, stop);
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
        CPLErrorReset();
        layer->SetSpatialFilter(query.get());
        if (CPLGetLastErrorType() >= CE_Failure) {
            throw std::runtime_error("Cannot filter OpenSeaMap surface source " + input.string() + ": " + CPLGetLastErrorMsg());
        }
        for (;;) {
            checkStop(stop);
            CPLErrorReset();
            const OgrFeature row{layer->GetNextFeature(), OGRFeature::DestroyFeature};
            if (CPLGetLastErrorType() >= CE_Failure) {
                throw std::runtime_error("Cannot read OpenSeaMap surface source " + input.string() + ": " + CPLGetLastErrorMsg());
            }
            if (!row) break;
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
