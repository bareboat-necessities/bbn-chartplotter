/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "categories.hpp"

#include <chart_api/chart/language.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <utility>

namespace chart::app::search {
namespace {
using ui::tr;
using chart_api::chart::FoundObject;
using chart_api::chart::ObjectKind;

constexpr std::string_view facility = "categoryOfSmallCraftFacility", harbour = "categoryOfHarbourFacility",
                           service = "osea:service";

std::vector<ObjectKind> all(std::initializer_list<const char*> classes) {
    std::vector<ObjectKind> kinds;
    for (const auto* name : classes) kinds.push_back({name});
    return kinds;
}

ObjectKind some(std::string_view name, std::string_view attribute, std::vector<std::string> values) {
    return {std::string(name), std::string(attribute), std::move(values)};
}

// Classes that share a word and a picture.
struct Kind {
    std::string_view name, title, icon;
    Tint tint{};
};
constexpr Kind kinds[]{
    {"AdministrationArea", "Region", "chart", Tint::violet},
    {"AnchorBerth", "Anchorage", "anchor", Tint::sky},
    {"AnchorageArea", "Anchorage", "anchor", Tint::sky},
    {"Berth", "Berth", "marina", Tint::sky},
    {"Bridge", "Bridge", "bridge", Tint::violet},
    {"Building", "Building", "home", Tint::amber},
    {"BuiltUpArea", "Town", "home", Tint::amber},
    {"Canal", "Water", "current", Tint::sky},
    {"CardinalBeacon", "Beacon", "buoy", Tint::accent},
    {"CardinalBuoy", "Buoy", "buoy", Tint::accent},
    {"CoastGuardStation", "Coast guard", "lifebuoy", Tint::coral},
    {"DredgedArea", "Channel", "monitoring-route", Tint::sky},
    {"EmergencyWreckMarkingBuoy", "Buoy", "buoy", Tint::accent},
    {"Fairway", "Channel", "monitoring-route", Tint::sky},
    {"FoulGround", "Foul ground", "wreck", Tint::coral},
    {"Gate", "Gate", "lock", Tint::sky},
    {"HarbourAreaAdministrative", "Harbor", "marina", Tint::sky},
    {"HarbourBasin", "Harbor", "marina", Tint::sky},
    {"HarbourFacility", "Harbor", "marina", Tint::sky},
    {"InstallationBuoy", "Mooring", "mooring", Tint::accent},
    {"IsolatedDangerBeacon", "Beacon", "buoy", Tint::accent},
    {"IsolatedDangerBuoy", "Buoy", "buoy", Tint::accent},
    {"Lake", "Water", "current", Tint::sky},
    {"LandArea", "Land", "chart", Tint::amber},
    {"LandRegion", "Land", "chart", Tint::amber},
    {"Landmark", "Landmark", "location-generic", Tint::violet},
    {"LateralBeacon", "Beacon", "buoy", Tint::accent},
    {"LateralBuoy", "Buoy", "buoy", Tint::accent},
    {"LightAirObstruction", "Light", "lighthouse", Tint::amber},
    {"LightAllAround", "Light", "lighthouse", Tint::amber},
    {"LightFloat", "Light", "lighthouse", Tint::amber},
    {"LightFogDetector", "Light", "lighthouse", Tint::amber},
    {"LightSectored", "Light", "lighthouse", Tint::amber},
    {"LightVessel", "Light", "lighthouse", Tint::amber},
    {"LockBasin", "Lock", "lock", Tint::sky},
    {"LockBasinPart", "Lock", "lock", Tint::sky},
    {"MooringArea", "Mooring", "mooring", Tint::accent},
    {"MooringBuoy", "Mooring", "mooring", Tint::accent},
    {"Obstruction", "Obstruction", "warning-google", Tint::coral},
    {"RescueStation", "Rescue station", "lifebuoy", Tint::coral},
    {"RestrictedArea", "Restricted area", "warning-google", Tint::violet},
    {"River", "Water", "current", Tint::sky},
    {"SafeWaterBeacon", "Beacon", "buoy", Tint::accent},
    {"SafeWaterBuoy", "Buoy", "buoy", Tint::accent},
    {"SeaAreaNamedWaterArea", "Water", "current", Tint::sky},
    {"ShorelineConstruction", "Pier", "marina", Tint::sky},
    {"SmallCraftFacility", "Services", "service", Tint::amber},
    {"SpanFixed", "Bridge", "bridge", Tint::violet},
    {"SpanOpening", "Bridge", "bridge", Tint::violet},
    {"SpecialPurposeGeneralBeacon", "Beacon", "buoy", Tint::accent},
    {"SpecialPurposeGeneralBuoy", "Buoy", "buoy", Tint::accent},
    {"UnderwaterAwashRock", "Rock", "warning-google", Tint::coral},
    {"Wreck", "Wreck", "wreck", Tint::coral},
    {"osea:BoatCampsite", "Campsite", "home", Tint::accent},
    {"osea:CoastalRock", "Rock", "warning-google", Tint::coral},
    {"osea:CrewService", "Services", "service", Tint::amber},
    {"osea:FuelLocation", "Fuel", "fuel", Tint::coral},
    {"osea:Mooring", "Mooring", "mooring", Tint::accent},
    {"osea:SafetyEquipment", "Rescue equipment", "lifebuoy", Tint::coral},
    {"osea:Shoal", "Shoal", "warning-google", Tint::coral},
};
static_assert(std::ranges::is_sorted(kinds, {}, &Kind::name));

std::string_view attribute(const FoundObject& object, std::string_view name) {
    const auto found = std::ranges::find(object.attributes, name, &chart_api::chart::Attribute::name);
    return found == object.attributes.end() ? std::string_view{} : std::string_view(found->value);
}

void each(std::string_view list, auto visit) {
    while (!list.empty()) {
        const auto end = std::min(list.find(','), list.size());
        visit(list.substr(0, end));
        list.remove_prefix(std::min(end + 1, list.size()));
    }
}

bool lists(std::string_view list, std::string_view wanted) {
    bool found = false;
    each(list, [&](std::string_view value) { found |= value == wanted; });
    return found;
}

std::optional<double> number(std::string_view text) {
    double value{};
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (text.empty() || error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return {};
    return value;
}

// Clearances and depths. A rounded one never promises more than the chart.
std::string measure(double metres, bool feet) {
    if (feet) return std::format("{:.0f} ft", std::floor(metres / .3048 + 1e-6));
    return std::abs(metres) < 100 ? std::format("{:.1f} m", std::floor(metres * 10 + 1e-6) / 10)
                                  : std::format("{:.0f} m", std::floor(metres));
}

// "LandRegion" reads "Land region". Community classes have a prefix.
std::string inWords(std::string_view name) {
    if (name.starts_with("osea:")) name.remove_prefix(5);
    std::string words;
    for (const char c : name) {
        if (c >= 'A' && c <= 'Z' && !words.empty() && words.back() >= 'a' && words.back() <= 'z') {
            words += ' ';
            words += char(c - 'A' + 'a');
        } else words += c;
    }
    if (!words.empty() && words[0] >= 'a' && words[0] <= 'z') words[0] -= 'a' - 'A';
    return words;
}

std::string offers(const FoundObject& object) {
    static constexpr std::pair<std::string_view, std::string_view> facilities[]{
        {"1", "Visitor berths"}, {"2", "Yacht club"},   {"3", "Boat lift"}, {"5", "Repairs"}, {"9", "Groceries"},
        {"10", "Doctor"},        {"11", "Pharmacy"},    {"12", "Drinking water"}, {"13", "Fuel"}, {"14", "Electricity"},
        {"15", "Bottled gas"},   {"16", "Showers"},     {"17", "Laundry"},
        {"18", "Toilets"},       {"26", "Pump-out"},    {"28", "Slipway"},  {"32", "Repairs"},
    };
    static constexpr std::pair<std::string_view, std::string_view> services[]{
        {"bottled_gas", "Bottled gas"}, {"doctor", "Doctor"}, {"groceries", "Groceries"}, {"hospital", "Hospital"},
        {"laundry", "Laundry"}, {"pharmacy", "Pharmacy"}, {"showers", "Showers"}, {"toilets", "Toilets"},
        {"water", "Drinking water"},
    };
    std::string text;
    const auto add = [&](std::string_view values, const auto& table) {
        each(values, [&](std::string_view value) {
            const auto found = std::ranges::find(table, value, [](const auto& entry) { return entry.first; });
            if (found == std::end(table)) return;
            const auto word = tr(found->second);
            if (text.find(word) == text.npos) text += (text.empty() ? "" : ", ") + word;
        });
    };
    add(attribute(object, facility), facilities);
    add(attribute(object, service), services);
    return text;
}

// The colors of a mark from top to bottom, with the letters of INT 1.
std::string colors(std::string_view list) {
    static constexpr std::array<std::string_view, 14> letters{"", "W", "B", "R", "G", "Bu", "Y", "Gy", "Br", "Am", "Vi", "Or", "", ""};
    std::string text;
    each(list, [&](std::string_view value) {
        if (const auto code = number(value); code && *code > 0 && *code < double(letters.size())) text += letters[std::size_t(*code)];
    });
    return text;
}

} // namespace

std::span<const Category> categories() {
    static const std::vector<Category> list{
        {"Marinas", "marina", Tint::sky,
         {some("HarbourFacility", harbour, {"4", "5", "14"}), some("SmallCraftFacility", facility, {"1", "2", "26"})}},
        {"Anchorages", "anchor", Tint::sky, all({"AnchorageArea", "AnchorBerth"})},
        {"Moorings", "mooring", Tint::accent, all({"MooringBuoy", "MooringArea", "InstallationBuoy", "osea:Mooring"})},
        {"Fuel", "fuel", Tint::coral, {some("SmallCraftFacility", facility, {"13"}), {"osea:FuelLocation"}}},
        {"Services", "service", Tint::amber,
         {{"SmallCraftFacility"}, some("HarbourFacility", harbour, {"9", "14"}), {"osea:CrewService"}}},
        {"Slipways", "slipway", Tint::accent,
         {some("SmallCraftFacility", facility, {"28"}), some("ShorelineConstruction", "categoryOfShorelineConstruction", {"12", "13"})}},
        {"Locks", "lock", Tint::sky, {{"LockBasin"}, {"LockBasinPart"}, some("Gate", "categoryOfGate", {"4"})}},
        {"Bridges", "bridge", Tint::violet, {{"Bridge"}, {"SpanFixed"}, {"SpanOpening"}, some("Landmark", "categoryOfLandmark", {"26"})}},
        {"Lights", "lighthouse", Tint::amber,
         all({"LightAllAround", "LightSectored", "LightAirObstruction", "LightFogDetector", "LightVessel", "LightFloat"})},
        {"Buoys", "buoy", Tint::accent,
         all({"LateralBuoy", "CardinalBuoy", "IsolatedDangerBuoy", "SafeWaterBuoy", "SpecialPurposeGeneralBuoy",
              "EmergencyWreckMarkingBuoy", "LateralBeacon", "CardinalBeacon", "IsolatedDangerBeacon", "SafeWaterBeacon",
              "SpecialPurposeGeneralBeacon"})},
        {"Hazards", "wreck", Tint::coral,
         all({"Wreck", "UnderwaterAwashRock", "Obstruction", "FoulGround", "osea:CoastalRock", "osea:Shoal"})},
        {"Rescue", "lifebuoy", Tint::coral, all({"RescueStation", "CoastGuardStation", "osea:SafetyEquipment"})},
    };
    return list;
}

Look look(const FoundObject& object) {
    const std::string_view name = object.feature.objectClass;
    if (name == "HarbourFacility" && lists(attribute(object, harbour), "5")) return {tr("Marina"), "marina", Tint::sky};
    if (name == "SmallCraftFacility") {
        const auto list = attribute(object, facility);
        if (list == "13") return {tr("Fuel"), "fuel", Tint::coral};
        if (list == "28") return {tr("Slipway"), "slipway", Tint::accent};
        // NOAA gives the names of marinas to their pump-out stations.
        if (lists(list, "1") || lists(list, "2") || (lists(list, "26") && !object.feature.name.empty())) return {tr("Marina"), "marina", Tint::sky};
        if (!list.empty() && list.find(',') == list.npos)
            if (auto only = offers(object); !only.empty()) return {std::move(only), "service", Tint::amber};
    }
    if (name == "Gate" && attribute(object, "categoryOfGate") == "4") return {tr("Lock"), "lock", Tint::sky};
    if (name == "ShorelineConstruction" && (lists(attribute(object, "categoryOfShorelineConstruction"), "12") ||
                                            lists(attribute(object, "categoryOfShorelineConstruction"), "13")))
        return {tr("Slipway"), "slipway", Tint::accent};
    if (name == "Landmark" && attribute(object, "categoryOfLandmark") == "26") return {tr("Bridge"), "bridge", Tint::violet};
    const auto found = std::ranges::lower_bound(kinds, name, {}, &Kind::name);
    if (found != std::end(kinds) && found->name == name) return {tr(found->title), found->icon, found->tint};
    return {name.empty() ? object.feature.id.type : inWords(name), "location-generic", Tint::violet};
}

std::string facts(const FoundObject& object, bool feet) {
    if (!object.light.empty()) return ui::isolate(object.light);
    const std::string_view name = object.feature.objectClass;
    if (name == "SmallCraftFacility" || name == "HarbourFacility" || name.starts_with("osea:")) return offers(object);
    if (name.ends_with("Buoy") || name.ends_with("Beacon")) return ui::isolate(colors(attribute(object, "colour")));
    if (name == "Bridge" || name.starts_with("Span")) {
        std::optional<double> least;
        for (const auto* part : {"Safe", "Fixed", "Closed"}) {
            const auto value = number(attribute(object, std::string("verticalClearance") + part + ".verticalClearanceValue"));
            if (value && (!least || *value < *least)) least = value;
        }
        return least ? tr("Clearance") + " " + ui::isolate(measure(*least, feet)) : std::string{};
    }
    if (name == "Wreck" || name == "UnderwaterAwashRock" || name == "Obstruction") {
        const auto depth = number(attribute(object, "valueOfSounding"));
        return depth ? tr("Depth") + " " + ui::isolate(measure(*depth, feet)) : std::string{};
    }
    return {};
}

} // namespace chart::app::search
