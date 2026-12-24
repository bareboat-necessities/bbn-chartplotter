/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/portrayal.hpp"
#include "portrayal/point_fields.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/feature_names.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "portrayal/points/rule_feature.hpp"

#include <lua.hpp>
#include <glib.h>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>


namespace chart {
namespace point_detail {
using namespace std::string_view_literals;

using s57::attributes;
using s57::feature_codes;
using s57::geometry_codes;



// Whether the mark comes from OpenSeaMap tiles instead of an official chart.
bool community_mark(const EncPoint& point);

// Whether the mark comes from a real S-101 chart.
bool native_mark(const EncPoint& point);

std::string_view trimmed(std::string_view value);

template <typename T>
std::optional<T> number(std::string_view input) {
    input = trimmed(input);
    if (input.empty()) {
        return std::nullopt;
    }
    T value{};
    const auto end = input.data() + input.size();
    const auto result = std::from_chars(input.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end || !std::isfinite(value)) {
        return std::nullopt;
    }
    return value;
}

std::string_view unwrapped_list(std::string_view input);

// Visits the integers of a comma-separated list and skips other items.
void each_integer(std::string_view input, auto visit) {
    input = unwrapped_list(input);
    while (!input.empty()) {
        const auto delimiter = input.find(',');
        if (const auto parsed = number<int>(input.substr(0, delimiter))) visit(*parsed);
        if (delimiter == input.npos) break;
        input.remove_prefix(delimiter + 1);
    }
}

std::vector<int> integer_list(std::string_view input);

std::vector<std::vector<int>> seabed_layers(std::string_view input);

bool information_is(const EncPoint& point, std::string_view term);

std::optional<int> virtual_aid_type(const EncPoint& point);

bool morse_group(std::string_view group);

std::string paper_fog_caption(const EncPoint& point);

std::string paper_racon_caption(const EncPoint& point);

int vertical_technique(int s57_value);

bool bridge_opens(const EncPoint& feature);

const char* feature_code(const EncPoint& point, int primitive = 0);

std::string lua_error_text(lua_State* state);

class LuaStack {
public:
    explicit LuaStack(lua_State* value) : state(value), top(lua_gettop(state)) {}
    ~LuaStack() { lua_settop(state, top); }
    LuaStack(const LuaStack&) = delete;
    LuaStack& operator=(const LuaStack&) = delete;

private:
    lua_State* state;
    int top;
};

void call(lua_State* state, int arguments, int results);

void load_script(lua_State* state, std::string_view buffer, const char* name);

using LuaState = std::unique_ptr<lua_State, decltype(&lua_close)>;

LuaState new_lua_state();

int append_bytecode(lua_State*, const void* data, std::size_t size, void* output);

std::string compile_rule(lua_State* state, std::string_view source, const std::string& name);

// Finds a rule module for require(): bytecode when this Lua library accepts it,
// otherwise the source. Modules compile only when a feature first needs them.
int catalogue_searcher(lua_State* state);

void push_scaled(lua_State* state, double value);

void push_list_mask(lua_State* state, std::uint32_t mask);

void scale_field(lua_State* state, int feature, const char* name, double value);

class Rules {
public:
    Rules(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings);

    ~Rules() = default;
    Rules(const Rules&) = delete;
    Rules& operator=(const Rules&) = delete;

    [[nodiscard]] const PreparedCatalogue* catalogue() const { return catalogue_.get(); }

    // Give the state a fresh context for another cell or settings. The loaded
    // rule modules hold no per-feature state, so they are kept.
    void configure(const PortrayalSettings& settings);

    void set_safety_contour(double depth);

    bool point(const EncPoint& point, const char* module, std::optional<int> topmark, int primitive,
               int colocated_text, auto emit, auto text, const char* colocated_light = nullptr,
               std::span<const EncPoint* const> additional_sectors = {},
               std::optional<SoundingUnit> depthUnit = {}) {
        auto* state = state_.get();
        const LuaStack frame(state);
        load_module(module);
        lua_getglobal(state, depthUnit ? "ChartViewerRunWithDepth" : "ChartViewerRun");
        if (lua_getglobal(state, module) != LUA_TFUNCTION) {
            throw std::runtime_error("IHO rule does not implement the expected point entry");
        }
        feature_.read(point, module, primitive, topmark, additional_sectors);
        push_feature();
        if (colocated_light) {
            lua_pushstring(state, colocated_light);
            lua_setfield(state, -2, "_colocatedLight");
        }
        lua_rawgeti(state, LUA_REGISTRYINDEX, context_);
        lua_pushinteger(state, colocated_text);
        const bool highlight_date = chart_one_ && date_portrayal({get(point, "DATSTA"), get(point, "DATEND"),
            get(point, "PERSTA"), get(point, "PEREND")}, date_range_).highlight;
        lua_pushboolean(state, highlight_date);
        bool usesDepth = false;
        if (depthUnit) {
            lua_pushnumber(state, displaySoundingDepth(1.0, *depthUnit));
            lua_pushstring(state, *depthUnit == SoundingUnit::feet ? " ft" :
                                  *depthUnit == SoundingUnit::fathoms ? " fathoms" : "");
            call(state, 7, 2);
            usesDepth = lua_toboolean(state, -1);
            lua_pop(state, 1);
        } else {
            call(state, 5, 1);
        }
        for (std::size_t index = 1; index <= lua_rawlen(state, -1); ++index) {
            lua_geti(state, -1, static_cast<lua_Integer>(index));
            std::size_t size = 0;
            if (lua_istable(state, -1)) {
                lua_geti(state, -1, 1);
                if (const auto* label = lua_tolstring(state, -1, &size)) {
                    lua_geti(state, -2, 2);
                    const int priority = static_cast<int>(lua_tointeger(state, -1));
                    lua_pop(state, 1);
                    lua_geti(state, -2, 3);
                    const bool light_description = lua_toboolean(state, -1) != 0;
                    lua_pop(state, 1);
                    lua_geti(state, -2, 4);
                    const bool depth = lua_toboolean(state, -1) != 0;
                    lua_pop(state, 1);
                    text(std::string_view(label, size), priority, light_description, depth);
                }
                lua_pop(state, 1);
            } else if (const auto* instruction = lua_tolstring(state, -1, &size)) {
                emit(std::string_view(instruction, size));
            }
            lua_pop(state, 1);
        }
        return usesDepth;
    }

    void sounding(const Sounding& sounding, SoundingUnit unit, auto emit) {
        const auto depth = displaySoundingDepth(sounding.depth, unit);
        if (!std::isfinite(depth) || std::abs(depth) >= 100'000.0F) {
            return;
        }
        std::uint32_t techniques{};
        for (auto raw = sounding.vertical_technique; raw; raw &= raw - 1) {
            techniques |= std::uint32_t{1} << vertical_technique(std::countr_zero(raw));
        }
        // The rule depends only on these values and the context, and a cell
        // repeats them many times, so each distinct sounding runs Lua once.
        // Millimetres hold every decimal an S-57 sounding factor encodes.
        // Alternate-unit keys retain the source sounding's metric safety class.
        const auto shallow = unit == SoundingUnit::metres ? std::nullopt : std::optional{
            std::llround(static_cast<double>(sounding.depth) * 1000.0) <= std::llround(safety_depth_ * 1000.0)};
        const SoundingKey key{std::llround(depth * 1000.0), sounding.vertical_quality,
                              techniques, sounding.status, sounding.horizontal_quality, shallow};
        auto found = soundings_.find(key);
        if (found == soundings_.end()) {
            found = soundings_.emplace(key, evaluate_sounding(key)).first;
        }
        for (const auto& symbol : found->second.symbols) {
            emit(symbol->c_str(), found->second.offset);
        }
    }

private:
    struct SoundingKey {
        long long depth; // Thousandths of the displayed unit.
        std::uint32_t quality;
        std::uint32_t techniques;
        std::uint32_t status;
        std::uint8_t horizontal;
        std::optional<bool> shallow;

        bool operator==(const SoundingKey&) const = default;
    };
    struct SoundingKeyHash {
        std::size_t operator()(const SoundingKey& key) const {
            auto hash = std::hash<long long>{}(key.depth);
            for (const auto value : {key.quality, key.techniques, key.status, std::uint32_t{key.horizontal}}) {
                hash = hash * 1'000'003U ^ value;
            }
            return hash * 3U + (key.shallow ? (*key.shallow ? 1U : 2U) : 0U);
        }
    };
    struct SoundingSymbols {
        std::vector<const std::string*> symbols;
        float offset{};
    };

    SoundingSymbols evaluate_sounding(const SoundingKey& key);

    void load_module(const std::string& name);

    void push_feature();

    std::shared_ptr<const PreparedCatalogue> catalogue_;
    LuaState state_;
    double safety_depth_{};
    double safety_contour_{};
    double deep_contour_{};
    bool chart_one_{};
    std::optional<PortrayalDateRange> date_range_;
    std::unordered_set<std::string> loaded_;
    int context_{LUA_NOREF};
    int feature_metatable_{LUA_NOREF};
    RuleFeature feature_;
    // References to set elements survive rehash. The rule state owns both caches.
    std::unordered_set<std::string> soundingGlyphs_;
    std::unordered_map<SoundingKey, SoundingSymbols, SoundingKeyHash> soundings_;
};

// Lua states outlive the cells they portray: each compile borrows a configured
// state and returns it, so rule modules load once per state, not once per cell.
class RulesPool {
public:
    struct Return {
        void operator()(Rules* rules) const { instance().release(std::unique_ptr<Rules>(rules)); }
    };
    using Lease = std::unique_ptr<Rules, Return>;

    static Lease acquire(const std::shared_ptr<const PreparedCatalogue>& catalogue,
                         const PortrayalSettings& settings);

private:
    static RulesPool& instance() {
        // Never destroyed, so leases returned during exit stay valid.
        static auto* pool = new RulesPool;
        return *pool;
    }

    void release(std::unique_ptr<Rules> rules);

    std::mutex mutex_;
    std::vector<std::unique_ptr<Rules>> idle_;
};

std::shared_ptr<const PreparedCatalogue> prepared_for(const PortrayalAtlas& atlas);

inline constexpr float rad_per_degree = std::numbers::pi_v<float> / 180.0F;

inline constexpr std::uint32_t catalogueScaleInfinity = 2'147'483'647;

std::uint32_t visibilityDenominator(std::string_view value);

bool hasCategory(const EncPoint& point, Field attribute, std::initializer_list<int> codes);

std::uint64_t stableIdentity(std::string_view name, std::string_view type, float x, float y, std::uint32_t record);

std::uint64_t pointIdentity(const EncPoint& point);

struct SemanticLimit {
    VisibilityClass type;
    float metresPerPixel;
    float compilationFactor{8};
};

double nominalRange(const EncPoint& point);

SemanticLimit classify(const EncPoint& point, unsigned usageBand, bool inland);

float compilationLimit(float compilationScale, SemanticLimit limit, bool inland);

// OSEA v6 promotes lighthouse assemblies to 1:5M or 1:10M, including
// light_major records with no nominal range. Keep the source and rule
// limits, without the additional local chart compilation cap.
bool oseaPassageLight(const EncPoint& point, std::uint32_t sourceScale);

// Lower values are more dangerous. Marks without a known depth come first,
// so a charted depth can never hide a danger whose clearance is uncertain.
std::optional<float> hazardRank(const EncPoint& point);
VisibilityMetadata pointVisibility(const EncPoint& point, float compilationScale, unsigned usageBand, bool inland);

bool displayBase(std::string_view group);

float drawingScale(const VisibilityMetadata& visibility);

VisibilityMetadata annotationVisibility(VisibilityMetadata feature, bool lightDescription, bool name);

// Where an S-101 producer placed the text of a feature.
struct TextAnchor {
    float x{};
    float y{};
    float rotation_degrees{};
};

struct Placement {
    int priority{12};
    float x{};
    float y{};
    float rotation_degrees{};
    float max_scale{};
    float scale{1.0F};
    float world_units_per_pixel{};
    float text_vertical_offset{};
    float font_mm{3.51F};
    int text_horizontal{1};
    int text_vertical{2};
    bool magenta_text{};
    std::uint32_t rule_scale{};
    bool display_base{};
    bool ignores_source_scale{};
    bool enforceSourceScale{};
    std::optional<TextAnchor> text_anchor{};
};

VisibilityMetadata instructionVisibility(VisibilityMetadata feature, const Placement& placement);

inline void instructions(std::string_view list, Placement& placement, float feature_scale, auto emit, auto geometry) {
    while (!list.empty()) {
        const auto separator = list.find(';');
        const auto operation = list.substr(0, separator);
        const auto colon = operation.find(':');
        const auto verb = operation.substr(0, colon);
        if (colon != std::string_view::npos) {
            const auto argument = operation.substr(colon + 1);
            const auto comma = argument.find(',');
            if (verb == "PointInstruction") {
                emit(argument.substr(0, comma), placement);
            } else if (verb == "LocalOffset" && comma != std::string_view::npos) {
                placement.x = number<float>(argument.substr(0, comma)).value_or(0);
                placement.y = number<float>(argument.substr(comma + 1)).value_or(0);
            } else if (verb == "Rotation" && comma != std::string_view::npos) {
                placement.rotation_degrees = number<float>(argument.substr(comma + 1)).value_or(0);
            } else if (verb == "DrawingPriority") {
                placement.priority = std::clamp(number<int>(argument).value_or(12), 0, 31);
            } else if (verb == "ViewingGroup") {
                placement.display_base = displayBase(argument);
            } else if (verb == "ScaleMinimum") {
                placement.rule_scale = visibilityDenominator(argument);
                placement.ignores_source_scale = placement.display_base &&
                    number<double>(argument).value_or(0) == catalogueScaleInfinity;
                placement.max_scale = placement.ignores_source_scale ? 0.F :
                    stricter_scale_limit(feature_scale, static_cast<float>(placement.rule_scale));
            } else if (verb == "ScaleFactor") {
                placement.scale = std::clamp(number<float>(argument).value_or(1), 0.25F, 4.0F);
            } else if (verb == "TextAlignHorizontal") {
                placement.text_horizontal = argument == "Start" ? 3 : argument == "End" ? 2 : 1;
            } else if (verb == "TextAlignVertical") {
                placement.text_vertical = argument == "Top" ? 3 : argument == "Bottom" ? 1 : 2;
            } else if (verb == "TextPlacement" && comma != std::string_view::npos) {
                auto rest = argument.substr(comma + 1);
                const auto next = std::min(rest.find(','), rest.size());
                placement.text_anchor = TextAnchor{number<float>(argument.substr(0, comma)).value_or(0),
                    number<float>(rest.substr(0, next)).value_or(0),
                    number<float>(rest.substr(std::min(next + 1, rest.size()))).value_or(0)};
            } else if (verb == "TextVerticalOffset") {
                placement.text_vertical_offset = number<float>(argument).value_or(0);
            } else if (verb == "FontSize") {
                placement.font_mm = 0.351F * number<float>(argument).value_or(10);
            } else if (verb == "FontColor") {
                placement.magenta_text = argument == "CHMGD";
            } else {
                geometry(verb, argument);
            }
        } else if (verb == "ClearGeometry") {
            geometry(verb, std::string_view{});
        }
        if (separator == std::string_view::npos) {
            break;
        }
        list.remove_prefix(separator + 1U);
    }
}

inline constexpr std::string_view missing_symbol = "QUESMRK1";

struct PlanePoint {
    double x;
    double y;
};

class PointGeometry {
public:
    PointGeometry(const EncPoint& point, const PortrayalAtlas& atlas, EncScene& scene, bool enabled,
                  bool runtime);

    bool instruction(std::string_view operation, std::string_view argument, float max_scale,
                     VisibilityMetadata visibility);

    [[nodiscard]] std::optional<PlanePoint> geographic_ray_end() const { return geographic_ray_end_; }

private:
    enum class Geometry { none, ray, arc };

    static std::array<std::string_view, 5> split(std::string_view arguments);

    static PlanePoint offset(PlanePoint origin, double bearing, double distance) {
        const double angle = bearing * (std::numbers::pi / 180.0);
        return {origin.x + std::sin(angle) * distance, origin.y + std::cos(angle) * distance};
    }

    void quad(PlanePoint a, PlanePoint b, PlanePoint c, PlanePoint d);

    // Whether the catalogue gives the current figure in display millimetres.
    [[nodiscard]] bool display_sized() const { return geometry_ == Geometry::arc || local_ray_; }

    bool arc();

    bool ray();

    PlanePoint origin_;
    const PortrayalAtlas& atlas_;
    std::vector<ChartVertex>& triangles_;
    std::vector<PointTriangleRun>& metadata_;
    std::size_t firstRun_;
    bool runtime_;
    double scale_;
    std::uint32_t source_record_;
    VisibilityMetadata visibility_{};
    float max_scale_{};
    PlanePoint center_{};
    Geometry geometry_{};
    double radius_{};
    double direction_{};
    double sweep_{};
    double length_{};
    double width_{};
    std::uint32_t color_{};
    bool dash_{};
    bool geographic_ray_{};
    bool local_ray_{};
    std::optional<PlanePoint> geographic_ray_end_;
};

enum class LabelOrder { demonstration, navigation, sounding, feature_name, berth_name, other };
inline constexpr std::size_t sounding_layer = 18;
inline constexpr std::size_t text_layer = 30;

bool is_feature_name(LabelOrder order);

LabelOrder feature_name_order(std::string_view feature_class);

LayoutKind layout_kind(LabelOrder order);

LayoutKind markKind(VisibilityClass category);

struct LightLabelObstacles {
    std::optional<PlanePoint> ray_end;
    std::optional<ChartBounds> flare;
};

struct LabelFootprint {
    ChartBounds pixels;
    float x;
    float y;
    float world_units_per_pixel;
    float max_scale;
    std::size_t layer;
    std::size_t first;
    std::size_t last;
    LabelOrder order;
    float rank;
    bool movable;
    LightLabelObstacles light;
    bool paperCaption{};
};

struct SymbolOutput {
    const PortrayalAtlas& atlas;
    MappingStats stats;
    std::array<std::vector<SymbolInstance>, 32> layers;
    std::vector<LabelFootprint> labels;
    std::uint32_t next_group{};
    std::uint32_t source_record{};
    std::uint64_t sourceOrder{};
    VisibilityMetadata visibility{};

    bool emit(std::string_view name, float world_x, float world_y, const Placement& placement,
              bool count_missing = true);

    void mark(std::size_t layer, std::uint32_t group, LayoutKind kind);

    void prepare_view_labels();

    void label_footprint(std::size_t layer, std::size_t first, LabelOrder order, float rank,
                         bool movable, LightLabelObstacles light = {}, bool paperCaption = false);

    void emit_motif(const EncPoint& point, bool interactive);
};

// Apply a shared label layout during preprocessing. Every glyph in a word gets
// the same placement and visibility scale in the Vulkan and PDF paths.
inline constexpr float label_gap = 1.5F;

float pixel_scale(const LabelFootprint& label, float scale_denominator);

ChartBounds label_bounds(const LabelFootprint& label, float scale_denominator);

bool label_intersection(const ChartBounds& left, const ChartBounds& right);

ChartBounds rotated_symbol_bounds(const SymbolInstance& symbol);

bool label_crosses_light_ray(const LabelFootprint& label, float scale);

bool label_intersection_at_any_zoom(const LabelFootprint& left, const LabelFootprint& right,
                                    float widest_scale);

class LabelIndex {
public:
    LabelIndex(float cell_size, bool chart1) : cell_size_(cell_size), chart1_(chart1) {}

    [[nodiscard]] bool overlaps(const LabelFootprint& label, float scale_denominator) const;

    void insert(const LabelFootprint& label);

private:
    static ChartBounds envelope(const LabelFootprint& label, float scale_denominator);

    bool visit(const ChartBounds& bounds, auto callback) const {
        const auto bin = [&](float value) { return static_cast<std::int32_t>(std::floor(value / cell_size_)); };
        for (auto y = bin(bounds.min_y), last = bin(bounds.max_y); y <= last; ++y) {
            for (auto x = bin(bounds.min_x), end = bin(bounds.max_x); x <= end; ++x) {
                const auto id = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(y)) << 32U) |
                                static_cast<std::uint32_t>(x);
                if (callback(id)) {
                    return true;
                }
            }
        }
        return false;
    }

    float cell_size_;
    bool chart1_;
    std::unordered_map<std::uint64_t, std::vector<const LabelFootprint*>> cells_;
};

std::optional<PlanePoint> label_offset(LabelFootprint label, const LabelIndex& labels, const LabelIndex& marks);

inline float shiftChartOneLabel(LabelFootprint& label, const auto& overlaps) {
    const auto blocked = [&] {
        return (label.light.flare && label_intersection(label.pixels, *label.light.flare)) ||
               label_crosses_light_ray(label, label.max_scale) || overlaps();
    };
    if (!label.movable || !blocked()) return 0;
    const auto original = label.pixels;
    const auto height = original.max_y - original.min_y + 2.0F * label_gap;
    for (const auto rows : {1.0F, -1.0F, 2.0F, -2.0F, 2.5F, -2.5F}) {
        const auto shift = rows * height;
        label.pixels.min_y = original.min_y + shift;
        label.pixels.max_y = original.max_y + shift;
        if (!blocked()) return shift;
    }
    label.pixels = original;
    return 0;
}

void layout_labels(SymbolOutput& output, float compilation_scale, bool chart1);

std::uint64_t position_key(float x, float y);

std::uint64_t position_key(const EncPoint& point);

struct LightLocation {
    const EncPoint* first_light{};
    const char* first_rule{};
    const char* second_rule{};
    int descriptions{};

    void add(const EncPoint& light);

    [[nodiscard]] const char* neighbor(const EncPoint& light) const {
        return &light == first_light ? second_rule : first_rule;
    }
};

using SectorKey = std::pair<std::string_view, std::string_view>;
using SectorGroups = std::map<SectorKey, std::vector<const EncPoint*>>;

SectorKey sector_key(const EncPoint& point);

SectorGroups sector_groups(std::span<const EncPoint> points);

bool buoy_or_beacon(const EncPoint& point);

inline void feature_references(const EncPoint& point, auto visit) {
    auto links = get(point, "LNAM_REFS");
    if (links.starts_with('(') && links.ends_with(')')) {
        const auto start = links.find(':');
        if (start == std::string_view::npos) {
            return;
        }
        links = links.substr(start + 1, links.size() - start - 2);
    }
    while (!links.empty()) {
        const auto comma = links.find(',');
        visit(trimmed(links.substr(0, comma)));
        if (comma == std::string_view::npos) {
            return;
        }
        links.remove_prefix(comma + 1);
    }
}

class TopmarkAssociations {
public:
    explicit TopmarkAssociations(const std::vector<EncPoint>& points);

    [[nodiscard]] bool attached(const EncPoint& point) const { return attached_.contains(&point); }

    [[nodiscard]] const EncPoint* mark(const EncPoint& point) const {
        const auto found = supports_.find(&point);
        return found != supports_.end() ? found->second : nullptr;
    }

private:
    void link(const EncPoint& support, const EncPoint& mark);

    std::unordered_map<const EncPoint*, const EncPoint*> supports_;
    std::unordered_set<const EncPoint*> attached_;
};

bool label(SymbolOutput& output, const EncPoint& point, const Chart1PointInstruction& command, float max_scale,
           std::optional<TextAnchor> anchor = {});

void chart1_symbols(SymbolOutput& output, Rules& rules, const EncPoint& point, float max_scale, bool chart1,
                    bool inland);

// S-65 Annex B §10.1.1 has no S-101 conversion for an area RECTRC. For
// S-57 inputs, retain its S-52 lookup using the corresponding catalogue artwork.
std::vector<std::string> recommended_track_area(const EncPoint& feature, bool plain_boundaries);
} // namespace point_detail

using namespace point_detail;


struct S101GeometryPortrayal::Implementation {
    Implementation(std::shared_ptr<const PreparedCatalogue> catalogue, const PortrayalSettings& settings)
        : rules(RulesPool::acquire(catalogue, settings)), plain_boundaries(settings.plain_boundaries) {}

    RulesPool::Lease rules;
    bool plain_boundaries;
    std::unordered_set<std::string> diagnosed;
};


namespace point_detail {
struct PointName {
    std::string text;
    bool visible{true};
};

using PointNames = std::unordered_map<const EncPoint*, PointName>;

PointNames point_names(std::span<const EncPoint> points);
} // namespace point_detail

} // namespace chart
