/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/community.hpp"

#include "enc/s101_text.hpp"
#include "portrayal/community_symbols.hpp"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <iterator>
#include <span>
#include <utility>

namespace chart::native_enc_detail {
namespace {

using Name = std::string_view;

struct Choice {
    Name value, symbol;
};

template <std::size_t N>
consteval bool drawn(const Choice (&choices)[N]) {
    return std::ranges::all_of(choices, [](const Choice& choice) {
        return communitySymbol(choice.symbol) || choice.symbol.starts_with("NOTMRK");
    });
}

template <std::size_t N>
Name symbolFor(const Choice (&choices)[N], Name value, Name other = {}) {
    const auto found = std::ranges::find(choices, value, &Choice::value);
    return found == std::end(choices) ? other : found->symbol;
}

constexpr Choice notices[]{
    {"no_entry", "OSN_NO_ENTRY"}, {"closed_area", "OSN_NO_ENTRY"},
    {"entry_permitted", "OSN_ENTRY"}, {"prohibition_ends", "OSN_ENDS"},
    {"no_overtaking", "OSN_NO_OVERTAKE"}, {"no_convoy_overtaking", "OSN_NO_OVERTAKE"},
    {"no_passing", "OSN_NO_PASS"}, {"no_convoy_passing", "OSN_NO_PASS"},
    {"no_berthing", "OSN_NO_BERTH"}, {"no_berthing_lateral_limit", "OSN_NO_BERTH"},
    {"no_anchoring", "OSN_NO_ANCHOR"}, {"no_mooring", "OSN_NO_MOOR"}, {"no_turning", "OSN_NO_TURN"},
    {"no_wash", "OSN_NO_WASH"}, {"no_passage_left", "OSN_NO_LEFT"}, {"no_passage_right", "OSN_NO_RIGHT"},
    {"no_motor_craft", "OSN_NO_MOTOR"}, {"no_sport_craft", "OSN_NO_SPORT"}, {"no_waterskiing", "OSN_NO_SKI"},
    {"no_sailing_craft", "OSN_NO_SAIL"}, {"no_unpowered_craft", "OSN_NO_ROW"},
    {"no_sailboards", "OSN_NO_WINDSURF"}, {"no_high_speeds", "OSN_NO_SPEED"},
    {"no_launching_beaching", "OSN_NO_BEACH"}, {"no_waterbikes", "OSN_NO_WATERBIKE"},
    {"no_swimming", "OSN_NO_SWIM"},
    {"move_to_left", "OSN_LEFT"}, {"move_to_right", "OSN_RIGHT"}, {"move_to_port", "OSN_LEFT"},
    {"move_to_starboard", "OSN_RIGHT"}, {"keep_to_port", "OSN_LEFT"}, {"keep_to_starboard", "OSN_RIGHT"},
    {"cross_to_port", "OSN_LEFT"}, {"cross_to_starboard", "OSN_RIGHT"},
    {"stop", "OSN_STOP"}, {"speed_limit", "OSN_SPEED"}, {"sound_horn", "OSN_HORN"},
    {"keep_lookout", "OSN_LOOKOUT"}, {"give_way_junction", "OSN_GIVE_WAY"},
    {"give_way_crossing", "OSN_GIVE_WAY"}, {"make_radio_contact", "OSN_RADIO"},
    {"limited_depth", "OSN_DEPTH"}, {"limited_headroom", "OSN_HEADROOM"}, {"limited_width", "OSN_WIDTH"},
    {"navigation_restrictions", "OSN_RESTRICTED"}, {"channel_distance_left", "OSN_FROM_LEFT"},
    {"channel_distance_right", "OSN_FROM_RIGHT"},
    {"channel_two_way", "OSN_TWO_WAY"}, {"channel_one_way", "OSN_ONE_WAY"},
    {"opening_to_left", "OSN_LIMIT_LEFT"}, {"opening_to_right", "OSN_LIMIT_RIGHT"},
    {"proceed_to_left", "OSN_GO_LEFT"}, {"proceed_to_right", "OSN_GO_RIGHT"},
    {"overhead_cable", "OSN_CABLE"}, {"weir", "OSN_WEIR"}, {"ferry_independent", "OSN_FERRY"},
    {"ferry_non_independent", "OSN_CABLE_FERRY"}, {"berthing_lateral_limit", "OSN_BERTH_LIMIT"},
    {"berthing_lateral_limits", "OSN_BERTH_LIMIT"}, {"berth_rafting_limit", "OSN_BERTH"},
    {"vehicle_loading_berth", "OSN_VEHICLES"}, {"anchoring_permitted", "OSN_ANCHOR"},
    {"mooring_permitted", "OSN_MOOR"}, {"turning_area", "OSN_TURN"}, {"drinking_water", "OSN_WATER"},
    {"telephone", "OSN_PHONE"}, {"radio_information", "OSN_CHANNEL"},
    {"motor_craft_permitted", "OSN_MOTOR"}, {"sport_craft_permitted", "OSN_SPORT"},
    {"waterskiing_permitted", "OSN_SKI"}, {"sailing_craft_permitted", "OSN_SAIL"},
    {"unpowered_craft_permitted", "OSN_ROW"}, {"sailboards_permitted", "OSN_WINDSURF"},
    {"high_speeds_permitted", "OSN_FAST"}, {"launching_beaching_permitted", "OSN_BEACH"},
    {"waterbikes_permitted", "OSN_WATERBIKE"}, {"swimming_permitted", "OSN_SWIM"},
};
static_assert(drawn(notices));

constexpr Choice services[]{
    {"groceries", "OSM_GROCERIES"}, {"pharmacy", "OSM_PHARMACY"}, {"doctor", "OSM_DOCTOR"},
    {"hospital", "OSM_HOSPITAL"}, {"laundry", "OSM_LAUNDRY"}, {"showers", "OSM_SHOWERS"},
    {"toilets", "OSM_TOILETS"}, {"water", "OSM_WATER"}, {"bottled_gas", "OSM_BOTTLED_GAS"},
    {"waste", "OSM_WASTE"}, {"transport", "OSM_TRANSPORT"},
};
static_assert(drawn(services));

constexpr Choice equipment[]{
    {"life_ring", "OSM_LIFE_RING"}, {"throw_line", "OSM_THROW_LINE"}, {"rescue_equipment", "OSM_RESCUE"},
    {"defibrillator", "OSM_DEFIBRILLATOR"}, {"first_aid", "OSM_FIRST_AID"}, {"phone", "OSM_PHONE"},
};
static_assert(drawn(equipment));

constexpr Choice feeds[]{
    {"webcam", "OSM_WEBCAM"}, {"water_level", "OSM_WATER_LEVEL"}, {"weather", "OSM_WEATHER"},
};
static_assert(drawn(feeds));

constexpr Choice sports[]{
    {"kitesurfing", "OSM_KITESURFING"}, {"windsurfing", "OSM_WINDSURFING"}, {"surfing", "OSM_SURFING"},
    {"rowing", "OSM_ROWING"}, {"water_ski", "OSM_WATER_SKI"}, {"jet_ski", "OSM_JET_SKI"},
    {"parasailing", "OSM_KITESURFING"}, {"paddling", "OSM_PADDLING"}, {"sailing", "OSM_SAILING"},
};
static_assert(drawn(sports));

// One row for each class with a fixed appearance.
struct Appearance {
    Name type, symbol, stroke;
    bool geographic{};
};
constexpr Name plainLine = "dash,0.20,CHGRD", zoneLine = "dash,0.24,CHMGD", routeLine = "dash,0.32,CHMGD";
constexpr Appearance appearances[]{
    {"osea:Water", "", "dot,0.20,CHGRF", true},
    {"osea:Waterway", "", "dot,0.20,CHGRD", true},
    {"osea:IntertidalArea", "", "dash,0.20,CHGRF", true},
    {"osea:Shoal", "OSM_SHOAL", "dot,0.32,CHBLK", true},
    {"osea:CoastalRock", "OSM_ROCK", "solid,0.20,CSTLN", true},
    {"osea:ShoreSediment", "", "dash,0.20,LANDF", true},
    {"osea:Mooring", "OSM_MOORING", zoneLine},
    {"osea:FuelLocation", "OSM_FUEL", ""},
    {"osea:FishingSite", "OSM_FISHING", "dash,0.20,CHMGD"},
    {"osea:PaddleAccess", "OSM_PADDLING", "dash,0.20,CHMGD"},
    {"osea:BoatCampsite", "OSM_CAMPSITE", "dash,0.20,CHMGD"},
    {"osea:DiveSite", "OSM_DIVING", zoneLine},
    {"osea:CableCrossing", "OSM_CABLE", routeLine},
    {"osea:SubmarineCablePoint", "OSM_CABLE", routeLine},
    {"osea:Ford", "OSM_FORD", "dash,0.32,CHGRD"},
    {"osea:Whitewater", "OSM_WHITEWATER", "dash,0.32,CHBLK"},
    {"osea:TurningBasin", "OSM_TURNING", routeLine},
    {"osea:WaterSportsArea", "OSM_SAILING", routeLine},
    {"osea:Portage", "OSM_PORTAGE", "dash,0.32,LANDF"},
    {"osea:IceRoad", "OSM_ICE_ROAD", "dash,0.32,CHGRD"},
    {"osea:NoticeMark", "", plainLine},
    {"osea:CrewService", "", ""},
    {"osea:SafetyEquipment", "", ""},
    {"osea:LiveData", "", ""},
};
static_assert(std::ranges::all_of(appearances, [](const Appearance& row) {
    return row.symbol.empty() || communitySymbol(row.symbol);
}));

std::string word(const ChartFeature& feature, Name key) {
    const auto* field = featureAttribute(feature.attributes, key);
    return field ? attributeText(*field) : std::string{};
}

std::string tag(const ChartFeature& feature, Name key) {
    const auto* field = featureAttribute(feature.sourceAttributes, key);
    return field ? attributeText(*field) : std::string{};
}

std::vector<std::string> words(const ChartFeature& feature, Name key) {
    const auto* field = featureAttribute(feature.attributes, key);
    if (!field) return {};
    if (const auto* list = std::get_if<std::vector<std::string>>(field)) return *list;
    if (const auto* one = std::get_if<std::string>(field)) return {*one};
    return {};
}

std::string metres(double value) {
    const auto tenths = std::lround(value * 10);
    return std::to_string(tenths / 10) + (tenths % 10 ? "." + std::to_string(tenths % 10) : "") + " m";
}

// Captions stay short. The inspector has the full text.
void caption(std::string& output, std::string text) {
    constexpr std::size_t limit = 24;
    if (text.empty() || text.size() > limit) return;
    if (!output.empty()) output += " / ";
    output += text;
}

Name noticeSymbol(Name category, Name function) {
    if (const auto symbol = symbolFor(notices, category); !symbol.empty()) return symbol;
    if (category.starts_with("berthing_")) return "OSN_BERTH";
    if (category.starts_with("main_waterway") || category.starts_with("secondary_waterway")) return "OSN_CROSSING";
    // The board's function still tells what it asks for.
    if (function == "prohibition" || category.starts_with("no_")) return "NOTMRK01";
    if (function == "regulation" || function == "restriction") return "NOTMRK02";
    return "NOTMRK03";
}

void boards(CommunityMark& mark, const ChartFeature& feature) {
    constexpr std::size_t shown = 4;
    for (std::size_t i = 0; mark.symbols.size() < shown; ++i) {
        const auto entry = "osea:notice" + (i ? "[" + std::to_string(i) + "]" : std::string{}) + ".";
        const auto category = word(feature, entry + "osea:noticeCategory");
        const auto function = word(feature, entry + "osea:noticeFunction");
        const auto text = word(feature, entry + "text");
        if (category.empty() && function.empty() && text.empty()) break;
        mark.symbols.push_back(noticeSymbol(category, function));
        caption(mark.caption, text);
    }
    if (mark.symbols.empty()) mark.symbols.push_back("NOTMRK03");
}

// The kind of an object that only its source tags describe.
std::string kind(const ChartFeature& feature) {
    for (const auto key : {"seamark:type", "waterway", "man_made", "leisure", "natural", "amenity", "power", "landuse"}) {
        auto text = tag(feature, key);
        if (text.empty() || text == "yes") continue;
        std::ranges::replace(text, '_', ' ');
        return text;
    }
    return {};
}

} // namespace

CommunityMark communityMark(std::string_view type, const ChartFeature& feature) {
    CommunityMark mark;
    const auto row = std::ranges::find(appearances, type, &Appearance::type);
    if (row == std::end(appearances)) {
        // OSEA adds classes over time. Show that something is there.
        mark.symbols = {"OSM_OBJECT"};
        mark.stroke = plainLine;
        mark.onStructure = false;
        // The first label short enough for the chart: its tags, then its class.
        caption(mark.caption, kind(feature));
        if (mark.caption.empty() && !type.starts_with("osea:Unknown-")) caption(mark.caption, readableType(type));
        if (mark.caption.empty()) mark.caption = "unknown object";
        return mark;
    }
    if (!row->symbol.empty()) mark.symbols = {row->symbol};
    mark.stroke = row->stroke;
    mark.geographic = row->geographic;
    if (type == "osea:NoticeMark") {
        boards(mark, feature);
        mark.beside = true;
    } else if (type == "osea:CrewService") {
        mark.symbols = {symbolFor(services, word(feature, "osea:service"), "OSM_OBJECT")};
        mark.beside = true;
    } else if (type == "osea:SafetyEquipment") {
        mark.symbols = {symbolFor(equipment, word(feature, "osea:safetyEquipment"), "OSM_RESCUE")};
        mark.beside = true;
    } else if (type == "osea:LiveData") {
        for (const auto& feed : words(feature, "osea:liveData")) {
            if (const auto symbol = symbolFor(feeds, feed); !symbol.empty()) mark.symbols.push_back(symbol);
        }
        if (mark.symbols.empty()) mark.symbols = {"OSM_WATER_LEVEL"};
        mark.beside = true;
    } else if (type == "osea:WaterSportsArea") {
        std::vector<Name> chosen;
        for (const auto& sport : words(feature, "osea:waterSport")) {
            const auto symbol = symbolFor(sports, sport);
            if (!symbol.empty() && std::ranges::find(chosen, symbol) == chosen.end()) chosen.push_back(symbol);
        }
        if (!chosen.empty()) mark.symbols = std::move(chosen);
    } else if (type == "osea:TurningBasin") {
        // OSEA stores a whole number of metres as an integer.
        const auto* length = featureAttribute(feature.attributes, "osea:maximumLength");
        const auto* whole = length ? std::get_if<std::int64_t>(length) : nullptr;
        const auto* part = length ? std::get_if<double>(length) : nullptr;
        const double value = whole ? static_cast<double>(*whole) : part ? *part : 0;
        if (value > 0) caption(mark.caption, metres(value));
    } else if (type == "osea:Whitewater") {
        auto grade = tag(feature, "whitewater:section_grade");
        if (grade.empty()) grade = tag(feature, "whitewater:rapid_grade");
        caption(mark.caption, std::move(grade));
    } else if (type == "osea:Mooring") {
        // The quay or pontoon has its own symbol. Its mooring line still shows.
        mark.onStructure = false;
    } else if (type == "osea:Waterway") {
        const auto use = tag(feature, "waterway");
        if (use == "fish_pass") mark.symbols = {"OSM_FISHWAY"};
        if (use == "water_point") mark.symbols = {"OSM_WATER"};
        if (use == "turning_point") mark.symbols = {"OSM_TURNING"};
    } else if (type == "osea:IntertidalArea") {
        // It covers and uncovers. Keep the water below visible, because no
        // source states how far it dries.
        mark.fill = "DEPIT";
        mark.opacity = 0.45F;
    } else if (type == "osea:DiveSite") {
        mark.beside = true;
    } else if (type == "osea:ShoreSediment") {
        auto surface = tag(feature, "surface");
        if (surface.empty()) surface = tag(feature, "natural");
        std::ranges::replace(surface, '_', ' ');
        caption(mark.caption, std::move(surface));
    }
    return mark;
}

} // namespace chart::native_enc_detail
