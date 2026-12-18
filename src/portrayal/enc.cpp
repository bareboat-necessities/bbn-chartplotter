/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/osea_density.hpp"
#include "charts/chart_viewport.hpp"
#include "enc/feature_model_gdal.hpp"
#include "enc/osea.hpp"
#include "enc/s57_crosswalk.hpp"
#include "portrayal/area_geometry_cache.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/chart_projection.hpp"
#include "portrayal/feature_info.hpp"
#include "portrayal/feature_names.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "portrayal/safety_edges.hpp"
#include "cache/cache_file.hpp"

// Mapbox Earcut v2.2.4, commit 4811a2b69b91f6127a75e780de6e2113609ddabb (ISC).
#include "third_party/mapbox/earcut.hpp"

#include <gdal_priv.h>
#include <geos_c.h>
#include <ogrsf_frmts.h>
#include <sqlite3.h>
#include <zstd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace chart {
namespace {

using Color = std::uint32_t;

// Day colors from the IHO S-101 2.1.0 portrayal catalog's daySvgStyle.css.
constexpr Color no_data = rgba(147, 174, 187);
constexpr Color land_fill = rgba(191, 190, 143);
constexpr Color land_feature = rgba(141, 100, 46);
constexpr Color coastline = rgba(76, 91, 99);
constexpr Color contour = rgba(118, 140, 151);
constexpr Color deep_water = rgba(201, 237, 255);
constexpr Color shallow_water = rgba(97, 183, 255);
constexpr Color intertidal = rgba(88, 175, 156);
constexpr Color regulation = rgba(192, 69, 209);
constexpr Color general = rgba(0, 0, 0);

constexpr double degree = std::numbers::pi / 180;
constexpr std::size_t chart1_repeat_limit = 100'000;

using XY = Projection::Position;

class Bounds {
public:
    void include(XY point) {
        const auto x = static_cast<float>(point.x);
        const auto y = static_cast<float>(point.y);
        bounds_.min_x = std::min(bounds_.min_x, x);
        bounds_.min_y = std::min(bounds_.min_y, y);
        bounds_.max_x = std::max(bounds_.max_x, x);
        bounds_.max_y = std::max(bounds_.max_y, y);
    }

    [[nodiscard]] bool empty() const {
        return bounds_.min_x > bounds_.max_x || bounds_.min_y > bounds_.max_y;
    }

    [[nodiscard]] ChartBounds frame() const {
        auto result = bounds_;
        // Keep point-only or line-only cells frameable.
        constexpr float minimum_span = 20;
        if (result.max_x - result.min_x < minimum_span) {
            result.min_x -= minimum_span / 2;
            result.max_x += minimum_span / 2;
        }
        if (result.max_y - result.min_y < minimum_span) {
            result.min_y -= minimum_span / 2;
            result.max_y += minimum_span / 2;
        }
        return result;
    }

private:
    static constexpr float infinity_ = std::numeric_limits<float>::infinity();
    ChartBounds bounds_{infinity_, infinity_, -infinity_, -infinity_};
};

bool finite(XY point) {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

class ProjectFeature : public OGRDefaultGeometryVisitor {
public:
    explicit ProjectFeature(const Projection& projection) : projection_(projection) {}
    using OGRDefaultGeometryVisitor::visit;

    void visit(OGRPoint* point) override {
        const auto coordinate = projection_(point->getX(), point->getY());
        if (finite(coordinate)) {
            point->setX(coordinate.x);
            point->setY(coordinate.y);
        } else {
            valid = false;
        }
    }

    bool valid{true};

private:
    const Projection& projection_;
};

std::optional<double> number(const OGRFeature& feature, const char* field) {
    const int index = feature.GetFieldIndex(field);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const double value = feature.GetFieldAsDouble(index);
    if (!std::isfinite(value) || value == s57_empty_number) {
        return std::nullopt;
    }
    return value;
}

float feature_scale_limit(const OGRFeature& feature) {
    return static_cast<float>(std::max(0.0, number(feature, "SCAMIN").value_or(0)));
}

bool empty_number(const OGRFeature& feature, int index) {
    const auto type = feature.GetFieldDefnRef(index)->GetType();
    return (type == OFTInteger || type == OFTInteger64 || type == OFTReal) &&
        feature.GetFieldAsDouble(index) == s57_empty_number;
}

std::string legacy_text(const OGRFeature& row, int index) {
    if (row.GetFieldDefnRef(index)->GetType() == OFTIntegerList) {
        int count{};
        const auto* values = row.GetFieldAsIntegerList(index, &count);
        std::string result;
        for (int i{}; values && i < count; ++i) {
            if (i) result += ',';
            result += std::to_string(values[i]);
        }
        return result;
    }
    return row.GetFieldAsString(index);
}

std::string_view text_field(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? feature.GetFieldAsString(index) : "";
}

bool visible_on_dates(const OGRFeature& feature, const std::optional<PortrayalDateRange>& selection) {
    return !selection || date_portrayal({text_field(feature, "DATSTA"), text_field(feature, "DATEND"),
                                         text_field(feature, "PERSTA"), text_field(feature, "PEREND")}, selection).visible;
}

Color depth_color(const OGRFeature& feature, double safety_contour) {
    const auto minimum = number(feature, "DRVAL1");
    const auto maximum = number(feature, "DRVAL2");
    if (!minimum && !maximum) {
        return no_data;
    }
    if (minimum.value_or(maximum.value_or(0)) >= safety_contour &&
        (!maximum || *maximum > safety_contour)) {
        return deep_water;
    }
    if ((minimum && *minimum < 0) || (maximum && *maximum <= 0)) {
        return intertidal;
    }
    return shallow_water;
}

enum class Pass : std::size_t {
    water, land, structures, boundaries, hazards, count
};

struct PositionedSymbol {
    std::string_view glyph;
    double rotation{};
    double offset_x{};
    double offset_y{};
    float max_scale{};
    SoundingUnit depth_unit{SoundingUnit::any};
    bool display_base{};
    bool unbounded_base{};
};

struct PositionedText {
    std::string_view label;
    double offset_x{};
    double offset_y{-3.51};
    int font_size{10};
    int horizontal{1};
    int vertical{2};
    bool magenta{};
    float max_scale{};
    SoundingUnit depth_unit{SoundingUnit::any};
};

struct PositionedFill {
    std::string_view name;
    float max_scale{};
};

struct PlaceName {
    std::optional<XY> anchor;
    std::vector<XY> repeats;
    double extent{-1.0};

    bool consider(XY position, double size) {
        if (finite(position) && size > extent) {
            anchor = position;
            extent = size;
            repeats.clear();
            return true;
        }
        return false;
    }

    void repeat(XY position, double spacing) {
        const auto nearby = [&](XY existing) {
            return std::hypot(position.x - existing.x, position.y - existing.y) < 0.75 * spacing;
        };
        if (finite(position) && !nearby(*anchor) && std::ranges::none_of(repeats, nearby)) {
            repeats.push_back(position);
        }
    }
};

int fairway_sections(double span, double spacing) {
    // Leave room for the name at compilation scale and cap work on very long channels.
    constexpr int max_sections = 5;
    return std::max(1, static_cast<int>(std::min(span / spacing, static_cast<double>(max_sections))));
}

constexpr double fairway_label_spacing_mm = 65.0;

// OSEA can carry just the axis of a route or the edge of a zone.
// These S-101 rules require a surface.
bool osea_route_area(std::string_view acronym) {
    return acronym == "TSSLPT" || acronym == "ISTZNE" || acronym == "TWRTPT" ||
           acronym == "RCTLPT" || acronym == "DWRTPT" || acronym == "TSSCRS" || acronym == "TSSRON";
}

bool geographic_name_class(std::string_view acronym) {
    static constexpr std::string_view classes[]{
        "LNDARE", "LNDRGN", "BUAARE", "SEAARE", "RIVERS", "LAKARE", "CANALS",
        "DOCARE", "HRBARE", "HRBBSN", "FAIRWY", "WTWAXS", "ACHARE", "ACHBRT", "RESARE", "BRIDGE", "LNDMRK", "BUISGL",
    };
    return std::ranges::find(classes, acronym) != std::end(classes);
}

std::string catalogue_text_instruction(const PositionedText& text) {
    std::string escaped;
    escaped.reserve(text.label.size());
    for (const auto ch : text.label) {
        if (ch == '\'') {
            escaped += "''";
        } else if (static_cast<unsigned char>(ch) >= ' ' && ch != '\x7f') {
            escaped += ch;
        }
    }
    if (escaped.empty()) return {};

    const auto font_size = (text.font_size < 10 ? "0" : "") + std::to_string(text.font_size);
    const auto body_mm = text.font_size * (chart1_reference_text_mm / 10.0F);
    return "TX('" + escaped + "'," + std::to_string(text.horizontal) + ',' +
        std::to_string(text.vertical) + ",2,'151" + font_size + "'," +
        std::to_string(text.offset_x / body_mm) + ',' +
        std::to_string(text.offset_y / body_mm) + ',' +
        (text.magenta ? "CHMGD" : "CHBLK") + ",23)";
}

using SourcePosition = std::pair<double, double>;
using SourceSegment = std::array<SourcePosition, 2>;

struct ApproximateBoundary {
    std::set<SourceSegment> segments;
    std::vector<Chart1Stroke> strokes;
};

struct Style {
    Color fill{};
    Color edge{};
    Pass pass{Pass::boundaries};
    bool surface_symbol{};
    double width_mm{};
    std::string_view complex_line{};
    std::string_view pattern_fill{};
    bool dashed{};
    std::vector<Chart1Stroke> catalogue_strokes{};
    std::vector<PositionedFill> catalogue_fills{};
    std::vector<PositionedSymbol> catalogue_symbols{};
    std::vector<PositionedText> catalogue_text{};
    const ApproximateBoundary* approximate_boundary{};
    PlaceName* place_name{};
    const OseaBankDensity* banks{};
    float max_scale{};
    float fill_max_scale{};
};

using CatalogueCommands = std::array<std::vector<std::string>, soundingUnits.size()>;

Color chart_one_color(std::string_view token, const Chart1Patterns* patterns = nullptr) {
    if (patterns) {
        if (const auto color = patterns->palette.color(token)) {
            return color;
        }
    }
    // Preserve the day colors for programmatic callers without a loaded palette.
    static constexpr std::pair<std::string_view, Color> colors[]{
        {"ADINF", rgba(165, 165, 39)}, {"BKAJ1", rgba(14, 19, 21)},
        {"CHBLK", general}, {"CHCOR", rgba(227, 128, 57)}, {"CHGRD", coastline},
        {"CHYLW", rgba(225, 225, 57)},
        {"CHGRF", contour}, {"CHMGD", regulation}, {"DEPCN", contour}, {"DEPSC", coastline},
        {"CSTLN", coastline}, {"CHMGF", rgba(203, 169, 249)}, {"LANDF", land_feature},
        {"DEPDW", deep_water}, {"DEPMD", rgba(167, 217, 251)}, {"DEPMS", rgba(130, 202, 255)},
        {"DEPVS", shallow_water}, {"DEPIT", intertidal}, {"DNGHL", rgba(234, 84, 113)},
        {"LANDA", land_fill}, {"NINFO", rgba(227, 128, 57)}, {"NODTA", no_data},
        {"RADLO", rgba(47, 142, 32)}, {"RESBL", rgba(46, 123, 255)},
        {"TRFCD", regulation}, {"TRFCF", rgba(203, 169, 249)},
    };
    for (const auto& [name, color] : colors) {
        if (name == token) {
            return color;
        }
    }
    return 0;
}

Style chart_one_style(const OGRFeature& feature, const Chart1Patterns* patterns) {
    const int index = feature.GetFieldIndex("SYMINS");
    std::string_view instructions = index >= 0 && feature.IsFieldSetAndNotNull(index)
        ? feature.GetFieldAsString(index) : "";
    Style style{0, 0, Pass::hazards};
    if (instructions.empty()) {
        // S-52 SYMINS02 defines distinct defaults for curves and surfaces.
        const auto primitive = number(feature, "PRIM");
        if (primitive == 2) {
            style.catalogue_strokes.push_back({.color = "CHMGD", .width = 0.6, .interval = 20,
                .dashes = {{0, 3.6}, {7.2, 3.6}, {12.6, 3.6}, {17.4, 2.6}},
                .symbols = {{"NEWOBJ01L", 5.4}}});
        } else if (primitive == 3) {
            auto& stroke = style.catalogue_strokes.emplace_back();
            stroke.color = "CHMGD";
            stroke.width = 0.64;
            stroke.interval = 5.4;
            stroke.dashes = {{0, 3.6}};
            style.catalogue_symbols.push_back({.glyph = "NEWOBJ01"});
        }
        return style;
    }
    while (!instructions.empty()) {
        if (instructions.starts_with("TX(") || instructions.starts_with("TE(")) {
            // Text instructions may themselves contain semicolons and parentheses.
            break;
        }
        const auto delimiter = instructions.find(';');
        auto instruction = instructions.substr(0, delimiter);
        // The 2014 Chart 1 exchange set appends look-up table record metadata
        // to a few SYMINS geometry commands after their closing parenthesis.
        if (const auto metadata = instruction.find(")\","); metadata != std::string_view::npos) {
            instruction = instruction.substr(0, metadata + 1);
        }
        if (instruction.starts_with("AC(") && instruction.ends_with(')')) {
            const auto args = instruction.substr(3, instruction.size() - 4);
            const auto comma = args.find(',');
            style.fill = chart_one_color(args.substr(0, comma), patterns);
            if (style.fill && comma != std::string_view::npos) {
                const auto transparency_arg = args.substr(comma + 1);
                unsigned int level{};
                const auto* end = transparency_arg.data() + transparency_arg.size();
                const auto parsed = std::from_chars(transparency_arg.data(), end, level);
                if (parsed.ec == std::errc{} && parsed.ptr == end && level <= 3) {
                    style.fill = (style.fill & 0x00ff'ffffU) | ((255U * (4U - level) / 4U) << 24U);
                }
            }
        } else if (instruction.starts_with("LS(") && instruction.ends_with(')')) {
            const auto args = instruction.substr(3, instruction.size() - 4);
            const auto comma = args.rfind(',');
            if (comma == std::string_view::npos) {
                break;
            }
            style.edge = chart_one_color(args.substr(comma + 1), patterns);
            if (comma > 5) {
                unsigned int units{};
                const auto parsed = std::from_chars(args.data() + 5, args.data() + comma, units);
                if (parsed.ec == std::errc{} && parsed.ptr == args.data() + comma &&
                    units >= 1 && units <= 10) {
                    style.width_mm = units * 0.32;
                    style.dashed = args.starts_with("DASH,");
                }
            }
        } else if (instruction.starts_with("AP(") && instruction.ends_with(')')) {
            style.pattern_fill = instruction.substr(3, instruction.size() - 4);
        } else if (instruction.starts_with("LC(") && instruction.ends_with(')')) {
            style.complex_line = instruction.substr(3, instruction.size() - 4);
            if (style.complex_line == "NONHODAT" || style.complex_line == "SCLBDY51" ||
                style.complex_line == "QUESMRK1") {
                style.edge = coastline;
            } else if (style.complex_line == "CHCRDEL1" || style.complex_line == "CHCRID01" ||
                       style.complex_line == "CHRVDEL2" || style.complex_line == "CHRVID02" ||
                       style.complex_line == "INDHLT02") {
                style.edge = regulation;
            }
        }
        if (delimiter == std::string_view::npos) {
            break;
        }
        instructions.remove_prefix(delimiter + 1);
    }
    return style;
}

Style style_for(std::string_view acronym, const OGRFeature& feature, const Chart1Patterns* patterns,
                double safety_contour) {
    if (acronym == "NEWOBJ") {
        return chart_one_style(feature, patterns);
    }
    if (acronym == "DEPARE") {
        return {depth_color(feature, safety_contour), 0, Pass::water};
    }
    if (acronym == "DRGARE") {
        return {depth_color(feature, safety_contour), contour, Pass::structures};
    }
    if (acronym == "DEPCNT") {
        return {0, contour, Pass::water};
    }
    if (acronym == "M_NSYS") {
        // Show the direction glyph at the detail scale of the Chart 1 insets.
        const auto orientation = number(feature, "ORIENT");
        Style style{.edge = coastline, .complex_line = orientation ? "NAVARE51" : "MARSYS51"};
        if (orientation && *orientation >= 0 && *orientation <= 360) {
            const auto system = number(feature, "MARSYS");
            style.catalogue_symbols.push_back({.glyph = system == 1 ? "DIRBOYA1" :
                (system == 2 ? "DIRBOYB1" : "DIRBOY01"), .rotation = *orientation, .max_scale = 5000});
        }
        return style;
    }
    if (acronym == "SWPARE") {
        // Plain-boundary instructions from S-101 HighConfidenceDepthArea.lua.
        return {.edge = coastline, .surface_symbol = true, .width_mm = 0.32, .dashed = true};
    }

    static const std::unordered_map<std::string_view, Style> styles{
        {"UNSARE", {no_data, 0, Pass::water}},
        {"LNDARE", {land_fill, 0, Pass::land}},
        {"COALNE", {0, coastline, Pass::land}},
        {"SLCONS", {land_fill, coastline, Pass::structures}},
        {"FLODOC", {land_fill, coastline, Pass::structures}},
        {"PONTON", {land_fill, coastline, Pass::structures}},
        {"BUAARE", {land_feature, 0, Pass::structures}},
        {"BUISGL", {land_feature, land_feature, Pass::structures}},
        {"LNDMRK", {land_feature, land_feature, Pass::structures}},
        {"LAKARE", {shallow_water, coastline, Pass::structures}},
        {"RIVERS", {shallow_water, general, Pass::structures}},
        {"CANALS", {shallow_water, general, Pass::structures}},
        {"DOCARE", {shallow_water, general, Pass::structures}},
        {"LOKBSN", {shallow_water, general, Pass::structures}},
        {"DRYDOC", {land_fill, coastline, Pass::structures}},
        {"BRIDGE", {0, coastline, Pass::structures}},
        {"DYKCON", {0, coastline, Pass::structures}},
        {"DAMCON", {land_fill, coastline, Pass::structures}},
        {"CAUSWY", {land_fill, coastline, Pass::structures}},
        {"CONVYR", {.pass = Pass::structures}},
        {"ROADWY", {0, land_feature, Pass::structures}},
        {"RAILWY", {0, land_feature, Pass::structures}},
        {"RUNWAY", {0, land_feature, Pass::structures}},
        {"SLOTOP", {.pass = Pass::structures}},
        {"TUNNEL", {.pass = Pass::structures}},
        {"CBLOHD", {0, coastline, Pass::structures}},
        {"PIPOHD", {0, coastline, Pass::structures}},
        {"CBLSUB", {0, regulation, Pass::boundaries}},
        {"PIPSOL", {0, regulation, Pass::boundaries}},
        {"FAIRWY", {0, coastline, Pass::boundaries}},
        {"WTWAXS", {0, coastline, Pass::boundaries}},
        {"WTWPRF", {0, coastline, Pass::boundaries}},
        {"HRBBSN", {0, contour, Pass::boundaries}},
        {"NAVLNE", {0, general, Pass::boundaries}},
        {"RECTRC", {0, general, Pass::boundaries}},
        {"FERYRT", {0, coastline, Pass::boundaries}},
        {"ASLXIS", {0, regulation, Pass::boundaries}},
        {"DWRTCL", {0, general, Pass::boundaries}},
        {"DWRTPT", {0, coastline, Pass::boundaries}},
        {"TSSLPT", {0, regulation, Pass::boundaries}},
        {"TSSBND", {0, regulation, Pass::boundaries}},
        {"TSSCRS", {0, regulation, Pass::boundaries}},
        {"TSSRON", {0, regulation, Pass::boundaries}},
        {"TSEZNE", {0, regulation, Pass::boundaries}},
        {"ISTZNE", {0, regulation, Pass::boundaries}},
        {"RESARE", {0, regulation, Pass::boundaries, true}},
        {"AIRARE", {0, regulation, Pass::boundaries, true}},
        {"CTNARE", {0, regulation, Pass::boundaries, true}},
        {"ACHARE", {0, regulation, Pass::boundaries, true}},
        {"MIPARE", {0, regulation, Pass::boundaries, true}},
        {"FSHGRD", {0, regulation, Pass::boundaries}},
        {"DMPGRD", {0, regulation, Pass::boundaries}},
        {"SPLARE", {0, regulation, Pass::boundaries}},
        {"MARCUL", {0, regulation, Pass::boundaries}},
        {"OBSTRN", {0, general, Pass::hazards, true}},
        {"WRECKS", {0, general, Pass::hazards, true}},
    };
    const auto style = styles.find(acronym);
    return style == styles.end() ? Style{} : style->second;
}

std::optional<double> numeric_token(std::string_view value) {
    if (value.empty()) {
        return std::nullopt;
    }
    double result{};
    const auto* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end && std::isfinite(result)
        ? std::optional(result) : std::nullopt;
}

std::string_view take_token(std::string_view& input, char delimiter) {
    const auto boundary = input.find(delimiter);
    const auto token = input.substr(0, boundary);
    input.remove_prefix(boundary == std::string_view::npos ? input.size() : boundary + 1);
    return token;
}

std::uint32_t list_flags(const OGRFeature& feature, const char* field) {
    const auto index = feature.GetFieldIndex(field);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return 0;
    }
    const auto encoded = legacy_text(feature, index);
    std::string_view values = encoded;
    if (values.starts_with('(') && values.ends_with(')')) {
        take_token(values, ':');
        if (!values.empty()) {
            values.remove_suffix(1);
        }
    }
    std::uint32_t flags = 0;
    while (!values.empty()) {
        const auto token = take_token(values, ',');
        int code{};
        const auto* end = token.data() + token.size();
        const auto result = std::from_chars(token.data(), end, code);
        if (result.ec != std::errc{} || result.ptr != end || code <= 0 || code >= 32) {
            continue;
        }
        if (std::string_view(field) == "TECSOU") {
            // S-65 Annex B's S-57 to S-101 sounding technique conversions.
            if (code == 6) code = 18;
            else if (code == 7) code = 15;
            else if (code == 14) code = 17;
        }
        flags |= 1u << code;
    }
    return flags;
}

Chart1Stroke simple_stroke(std::string_view token) {
    const auto pattern = take_token(token, ',');
    Chart1Stroke stroke;
    stroke.width = numeric_token(take_token(token, ',')).value_or(0);
    stroke.color = token;
    if (pattern == "dash") {
        stroke.interval = 5.4;
        stroke.dashes = {{0, 3.6}};
    } else if (pattern == "dot") {
        stroke.interval = 1.8;
        stroke.dashes = {{0, 0.6}};
    }
    return stroke;
}

Style expand_catalogue_commands(const Chart1Patterns& patterns, std::span<const std::string> commands,
                                Pass pass, bool shallow_pattern, bool contour_label,
                                SoundingUnit depth_unit = SoundingUnit::any) {
    Style result{.pass = pass};
    Chart1Stroke pen;
    PositionedSymbol placement;
    PositionedText text;
    for (std::string_view command : commands) {
        constexpr std::string_view label_prefix = "TextInstruction:";
        constexpr std::string_view depth_prefix = "DepthTextInstruction:";
        const bool depth_text = command.starts_with(depth_prefix);
        if (depth_text || command.starts_with(label_prefix)) {
            text.label = command.substr(depth_text ? depth_prefix.size() : label_prefix.size());
            text.depth_unit = depth_text ? depth_unit : SoundingUnit::any;
            result.catalogue_text.push_back(text);
            continue;
        }
        while (!command.empty()) {
            auto argument = take_token(command, ';');
            const auto verb = take_token(argument, ':');
            if (verb == "ColorFill") {
                result.fill = chart_one_color(take_token(argument, ','), &patterns);
                result.fill_max_scale = placement.max_scale;
                const auto transparency = numeric_token(argument);
                if (result.fill && transparency && *transparency > 0.0 && *transparency <= 1.0) {
                    // S-100 expresses transparency, with zero denoting an opaque fill.
                    const auto alpha = static_cast<Color>(std::lround(255.0 * (1.0 - *transparency)));
                    result.fill = (result.fill & 0x00ff'ffffU) | (alpha << 24U);
                }
            } else if (verb == "AreaFillReference") {
                const auto fill = take_token(argument, ',');
                if (fill != "DIAMOND1" || shallow_pattern) {
                    result.catalogue_fills.push_back({fill, placement.max_scale});
                }
            } else if (verb == "SimpleLineStyle") {
                pen = simple_stroke(argument);
            } else if (verb == "LineInstruction") {
                const auto name = take_token(argument, ',');
                if (name == "_simple_" && pen.width > 0) {
                    result.catalogue_strokes.push_back(pen);
                    result.catalogue_strokes.back().max_scale = placement.max_scale;
                } else if (const auto named = patterns.parsed().lines.find(std::string(name)); named != patterns.parsed().lines.end()) {
                    for (auto stroke : named->second) {
                        stroke.max_scale = placement.max_scale;
                        result.catalogue_strokes.push_back(std::move(stroke));
                    }
                }
            } else if (verb == "ScaleMinimum") {
                const auto denominator = std::max(0.0, numeric_token(argument).value_or(0));
                placement.unbounded_base = placement.display_base && denominator == 2'147'483'647;
                placement.max_scale = static_cast<float>(denominator);
                text.max_scale = placement.max_scale;
            } else if (verb == "ViewingGroup") {
                const auto group = numeric_token(take_token(argument, ',')).value_or(0);
                placement.display_base = group >= 10'000 && group < 20'000;
            } else if (verb == "Rotation") {
                take_token(argument, ',');
                placement.rotation = numeric_token(take_token(argument, ',')).value_or(0);
            } else if (verb == "LocalOffset") {
                placement.offset_x = numeric_token(take_token(argument, ',')).value_or(0);
                placement.offset_y = numeric_token(argument).value_or(0);
                text.offset_x = placement.offset_x;
                text.offset_y = placement.offset_y;
            } else if (verb == "FontSize") {
                text.font_size = static_cast<int>(std::clamp(numeric_token(argument).value_or(10), 4.0, 30.0));
            } else if (verb == "FontColor") {
                text.magenta = argument == "CHMGD";
            } else if (verb == "TextAlignHorizontal") {
                text.horizontal = argument == "Center" ? 1 : (argument == "End" ? 2 : 3);
            } else if (verb == "TextAlignVertical") {
                text.vertical = argument == "Center" ? 2 : (argument == "Top" ? 3 : 1);
            } else if (verb == "PointInstruction") {
                placement.glyph = take_token(argument, ',');
                if (contour_label || !placement.glyph.starts_with("SAFCON")) {
                    placement.depth_unit = isDepthPortrayalSymbol(placement.glyph) ? depth_unit : SoundingUnit::any;
                    result.catalogue_symbols.push_back(placement);
                }
            }
        }
    }
    return result;
}

class Geos {
public:
    Geos() : context(GEOS_init_r()) {
        if (!context) {
            throw std::runtime_error("Cannot initialize the GEOS geometry engine");
        }
    }

    ~Geos() { GEOS_finish_r(context); }
    Geos(const Geos&) = delete;
    Geos& operator=(const Geos&) = delete;

    const GEOSContextHandle_t context;
};

struct GeosDeleter {
    GEOSContextHandle_t context;
    void operator()(GEOSGeometry* geometry) const {
        GEOSGeom_destroy_r(context, geometry);
    }
};
using GeosGeometry = std::unique_ptr<GEOSGeometry, GeosDeleter>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

using ApproximateEdges = std::unordered_map<int, std::vector<SourceSegment>>;

SourceSegment segment_at(const OGRLineString& source, int end) {
    const SourcePosition first{source.getX(end - 1), source.getY(end - 1)};
    const SourcePosition second{source.getX(end), source.getY(end)};
    return first <= second ? SourceSegment{first, second} : SourceSegment{second, first};
}

ApproximateEdges index_approximate_edges(GDALDataset& dataset) {
    ApproximateEdges edges;
    for_each_approximate_edge(dataset, [&](int id, const OGRLineString& line) {
        auto& segments = edges[id];
        segments.reserve(line.getNumPoints() - 1);
        for (int i = 1; i < line.getNumPoints(); ++i) segments.push_back(segment_at(line, i));
    });
    return edges;
}

// S-57 keeps QUAPOS on spatial records. Each sounding feature references one isolated node.
using NodeQualities = std::unordered_map<int, std::uint8_t>;

NodeQualities index_node_qualities(GDALDataset& dataset) {
    NodeQualities qualities;
    auto* layer = dataset.GetLayerByName("IsolatedNode");
    if (!layer) return qualities;
    layer->ResetReading();
    for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
         feature.reset(layer->GetNextFeature())) {
        const auto quality = number(*feature, "QUAPOS");
        if (quality && *quality >= 1 && *quality <= 11) {
            qualities.emplace(feature->GetFieldAsInteger("RCID"), static_cast<std::uint8_t>(*quality));
        }
    }
    return qualities;
}

std::uint8_t linked_node_quality(const OGRFeature& feature, const NodeQualities& qualities,
                                 const EncTopology* topology) {
    if (!topology && qualities.empty()) return 0;
    const auto id = feature.GetFieldIndex("NAME_RCID");
    const auto kind = feature.GetFieldIndex("NAME_RCNM");
    if (id < 0 || kind < 0) return 0;
    int count{};
    int names_count{};
    const auto* record_ids = feature.GetFieldAsIntegerList(id, &count);
    const auto* record_names = feature.GetFieldAsIntegerList(kind, &names_count);
    constexpr int isolated_node_record = 110;
    if (!record_ids || !record_names || count != 1 || names_count != 1 ||
        record_names[0] != isolated_node_record) {
        return 0;
    }
    if (topology) return topology->nodeQuality(record_ids[0]);
    const auto found = qualities.find(record_ids[0]);
    return found == qualities.end() ? 0 : found->second;
}

std::set<SourceSegment> linked_approximate_segments(const OGRFeature& feature, const ApproximateEdges& edges,
                                                   const EncTopology* topology) {
    std::set<SourceSegment> segments;
    if (!topology && edges.empty()) return segments;
    const auto id = feature.GetFieldIndex("NAME_RCID");
    const auto kind = feature.GetFieldIndex("NAME_RCNM");
    if (id < 0 || kind < 0) return segments;
    int count{};
    int names_count{};
    const auto* record_ids = feature.GetFieldAsIntegerList(id, &count);
    const auto* record_names = feature.GetFieldAsIntegerList(kind, &names_count);
    if (record_ids && record_names && count == names_count) {
        constexpr int edge_record = 130;
        for (int index = 0; index < count; ++index) {
            if (record_names[index] != edge_record) continue;
            if (topology) {
                topology->approximateEdge(record_ids[index], [&](const OGRLineString& line) {
                    for (int i = 1; i < line.getNumPoints(); ++i) segments.insert(segment_at(line, i));
                });
            } else if (const auto edge = edges.find(record_ids[index]); edge != edges.end()) {
                segments.insert(edge->second.begin(), edge->second.end());
            }
        }
    }
    return segments;
}

bool underwater_hazard(std::string_view acronym) {
    return acronym == "OBSTRN" || acronym == "UWTROC" || acronym == "WRECKS";
}

void checkPortrayalStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
}

class VertexBatch {
public:
    void spillTo(std::filesystem::path path, std::size_t* remaining, std::optional<StagedFile>* spill = nullptr) {
        path_ = std::move(path);
        remaining_ = remaining;
        spill_ = spill;
    }

    void push_back(ChartVertex vertex) {
        vertices_.push_back(vertex);
        ++size_;
        if (!path_.empty() && vertices_.size() == batchSize) flush();
    }

    void append(std::span<const ChartVertex> vertices) {
        size_ += vertices.size();
        if (path_.empty()) {
            vertices_.insert(vertices_.end(), vertices.begin(), vertices.end());
            return;
        }
        while (!vertices.empty()) {
            const auto count = std::min(batchSize - vertices_.size(), vertices.size());
            const auto batch = vertices.first(count);
            vertices_.insert(vertices_.end(), batch.begin(), batch.end());
            if (vertices_.size() == batchSize) flush();
            vertices = vertices.subspan(count);
        }
    }

    [[nodiscard]] std::size_t size() const { return size_; }

    std::vector<ChartVertex> take() { return std::move(vertices_); }

    void replay(const std::function<void(std::span<const ChartVertex>)>& consume, std::stop_token stop) {
        if (!consume) return;
        const auto publish = [&](std::span<const ChartVertex> vertices) {
            checkPortrayalStop(stop);
            consume(vertices);
            checkPortrayalStop(stop);
        };
        for (const auto& batch : prefix_) publish(batch);
        if (!stream_.is_open()) {
            if (!vertices_.empty()) publish(vertices_);
            return;
        }
        stream_.close();
        std::ifstream input(path_, std::ios::binary);
        input.exceptions(std::ios::badbit | std::ios::failbit);
        const auto written = size_ - vertices_.size() - prefix_.size() * batchSize;
        std::vector<ChartVertex> batch(batchSize);
        auto packed = std::make_unique_for_overwrite<char[]>(batchBytes);
        for (std::size_t offset = 0; offset < written; offset += batchSize) {
            checkPortrayalStop(stop);
            std::uint32_t length{};
            input.read(reinterpret_cast<char*>(&length), sizeof(length));
            if (!length) {
                input.read(reinterpret_cast<char*>(batch.data()), batchBytes);
            } else {
                if (length >= batchBytes) throw std::runtime_error("Invalid ENC vertex block length");
                input.read(packed.get(), length);
                if (ZSTD_decompress(batch.data(), batchBytes, packed.get(), length) != batchBytes) {
                    throw std::runtime_error("Invalid compressed ENC vertex block");
                }
            }
            publish(batch);
        }
        if (!vertices_.empty()) publish(vertices_);
    }

private:
    void flush() {
        if (!stream_.is_open()) {
            constexpr auto bytes = batchSize * sizeof(ChartVertex);
            if (remaining_ && *remaining_ >= bytes) {
                prefix_.emplace_back(vertices_.begin(), vertices_.end());
                *remaining_ -= bytes;
                vertices_.clear();
                return;
            }
            if (spill_) {
                if (!*spill_) spill_->emplace(path_);
                path_ = (*spill_)->path();
            }
            stream_.exceptions(std::ios::badbit | std::ios::failbit);
            stream_.open(path_, std::ios::binary | std::ios::trunc);
        }
        // Only full batches reach disk. Store a raw block if compression
        // cannot shrink it. The bounded in-memory prefix needs no encoding.
        auto packed = std::make_unique_for_overwrite<char[]>(batchBytes);
        const auto size = ZSTD_compress(packed.get(), batchBytes, vertices_.data(), batchBytes, -3);
        const std::uint32_t length = size < batchBytes ? static_cast<std::uint32_t>(size) : 0;
        stream_.write(reinterpret_cast<const char*>(&length), sizeof(length));
        if (length) stream_.write(packed.get(), length);
        else stream_.write(reinterpret_cast<const char*>(vertices_.data()), batchBytes);
        vertices_.clear();
    }

    // Both triangle and line batches must end at primitive boundaries.
    static constexpr std::size_t batchSize = AreaGeometryCache::chunkVertices;
    static constexpr std::size_t batchBytes = batchSize * sizeof(ChartVertex);
    std::size_t* remaining_{};
    std::optional<StagedFile>* spill_{};
    std::vector<std::vector<ChartVertex>> prefix_;
    std::vector<ChartVertex> vertices_;
    std::filesystem::path path_;
    std::ofstream stream_;
    std::size_t size_{};
};

struct DepthArea {
    struct PreparedDeleter {
        GEOSContextHandle_t context;
        void operator()(const GEOSPreparedGeometry* prepared) const {
            GEOSPreparedGeom_destroy_r(context, prepared);
        }
    };
    using Prepared = std::unique_ptr<const GEOSPreparedGeometry, PreparedDeleter>;
    GeosGeometry shape;
    double minimum;
    Prepared prepared;

    DepthArea(GeosGeometry area, double depth)
        : shape(std::move(area)), minimum(depth), prepared(nullptr, PreparedDeleter{shape.get_deleter().context}) {}
    bool crosses(const GEOSGeometry* hazard, bool is_point) {
        const auto context = shape.get_deleter().context;
        if (!prepared) {
            prepared.reset(GEOSPrepare_r(context, shape.get()));
        }
        if (!prepared) {
            return is_point ? GEOSCovers_r(context, shape.get(), hazard) == 1
                            : GEOSRelatePattern_r(context, shape.get(), hazard, "T********") == 1;
        }
        if (is_point) {
            return GEOSPreparedCovers_r(context, prepared.get(), hazard) == 1;
        }
        // A non-point hazard must enter the area's interior. Merely touching
        // the boundary should not make it a hazard in a different depth band.
        if (GEOSPreparedIntersects_r(context, prepared.get(), hazard) != 1) {
            return false;
        }
        if (GEOSPreparedContainsProperly_r(context, prepared.get(), hazard) == 1) {
            return true;
        }
        return GEOSRelatePattern_r(context, shape.get(), hazard, "T********") == 1;
    }
};

class DepthSpool {
public:
    DepthSpool(const std::filesystem::path& path, GEOSContextHandle_t context, std::stop_token stop)
        : context_(context), stop_(stop) {
        sqlite3* database{};
        const auto status = sqlite3_open_v2(chart::platform::narrow(path).c_str(), &database, SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE,
                                            nullptr);
        database_.reset(database);
        if (status != SQLITE_OK) fail();
        sqlite3_progress_handler(database_.get(), 1'000, [](void* context) -> int {
            return static_cast<const std::stop_token*>(context)->stop_requested();
        }, &stop_);
        // The same connection reads these private rows. Only spill pages
        // beyond the cache budget and discard the transaction on close.
        execute("PRAGMA cache_size=-512; PRAGMA temp_store=FILE; PRAGMA journal_mode=OFF; BEGIN;"
                "CREATE TABLE depths(id INTEGER PRIMARY KEY, depth REAL, wkb BLOB);"
                "CREATE VIRTUAL TABLE extents USING rtree(id, west, east, south, north);");
        writeShape_ = prepare("INSERT INTO depths(depth, wkb) VALUES(?, ?)");
        writeExtent_ = prepare("INSERT INTO extents VALUES(?, ?, ?, ?, ?)");
        query_ = prepare("SELECT depths.id, depths.depth FROM extents JOIN depths USING(id)"
                         " WHERE west<=? AND east>=? AND south<=? AND north>=? ORDER BY depths.depth DESC");
        readShape_ = prepare("SELECT wkb FROM depths WHERE id=?");
    }

    void add(const GEOSGeometry* shape, double depth) {
        const auto extent = envelope(shape);
        if (!extent) return;
        std::size_t length{};
        const auto release = [context = context_](unsigned char* bytes) { GEOSFree_r(context, bytes); };
        const std::unique_ptr<unsigned char, decltype(release)> wkb(
            GEOSGeomToWKB_buf_r(context_, shape, &length), release);
        if (!wkb) throw std::runtime_error("Cannot encode ENC depth geometry");
        auto* shapeSql = writeShape_.get();
        check(sqlite3_bind_double(shapeSql, 1, depth));
        check(sqlite3_bind_blob64(shapeSql, 2, wkb.get(), length, SQLITE_STATIC));
        complete(shapeSql);
        auto* extentSql = writeExtent_.get();
        check(sqlite3_bind_int64(extentSql, 1, sqlite3_last_insert_rowid(database_.get())));
        for (std::size_t i = 0; i < extent->size(); ++i) {
            check(sqlite3_bind_double(extentSql, i + 2, (*extent)[i]));
        }
        complete(extentSql);
    }

    std::optional<double> deepest(const GEOSGeometry* hazard) {
        checkPortrayalStop(stop_);
        const auto extent = envelope(hazard);
        if (!extent) return {};
        auto* query = query_.get();
        check(sqlite3_bind_double(query, 1, (*extent)[1]));
        check(sqlite3_bind_double(query, 2, (*extent)[0]));
        check(sqlite3_bind_double(query, 3, (*extent)[3]));
        check(sqlite3_bind_double(query, 4, (*extent)[2]));
        const bool point = GEOSGeomTypeId_r(context_, hazard) == GEOS_POINT;
        std::optional<double> depth;
        int status{};
        while ((status = sqlite3_step(query)) == SQLITE_ROW) {
            checkPortrayalStop(stop_);
            const auto id = sqlite3_column_int64(query, 0);
            auto& entry = recentAreas_[static_cast<std::size_t>(id) % recentAreas_.size()];
            bool crosses = false;
            if (entry && entry->first == id) {
                crosses = entry->second.crosses(hazard, point);
            } else {
                auto* read = readShape_.get();
                check(sqlite3_bind_int64(read, 1, id));
                if (sqlite3_step(read) != SQLITE_ROW) fail();
                const auto* wkb = static_cast<const unsigned char*>(sqlite3_column_blob(read, 0));
                const auto length = sqlite3_column_bytes(read, 0);
                GeosGeometry area(GEOSGeomFromWKB_buf_r(context_, wkb, length), GeosDeleter{context_});
                check(sqlite3_reset(read));
                if (!area) throw std::runtime_error("Cannot decode ENC depth geometry");
                if (length <= 32 * 1024) {
                    entry.emplace(id, DepthArea(std::move(area), sqlite3_column_double(query, 1)));
                    crosses = entry->second.crosses(hazard, point);
                } else {
                    crosses = (point ? GEOSCovers_r(context_, area.get(), hazard)
                        : GEOSRelatePattern_r(context_, area.get(), hazard, "T********")) == 1;
                }
            }
            if (crosses) {
                depth = sqlite3_column_double(query, 1);
                break;
            }
        }
        if (status != SQLITE_ROW && status != SQLITE_DONE) fail();
        check(sqlite3_reset(query));
        checkPortrayalStop(stop_);
        return depth;
    }

private:
    using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

    [[noreturn]] void fail() const {
        checkPortrayalStop(stop_);
        throw std::runtime_error(std::string("ENC depth workspace: ") +
                                 (database_ ? sqlite3_errmsg(database_.get()) : "cannot open"));
    }

    void check(int status) const { if (status != SQLITE_OK) fail(); }
    void execute(const char* sql) const { check(sqlite3_exec(database_.get(), sql, nullptr, nullptr, nullptr)); }

    Statement prepare(const char* sql) const {
        sqlite3_stmt* statement{};
        check(sqlite3_prepare_v2(database_.get(), sql, -1, &statement, nullptr));
        return Statement(statement, sqlite3_finalize);
    }

    void complete(sqlite3_stmt* statement) const {
        if (sqlite3_step(statement) != SQLITE_DONE) fail();
        check(sqlite3_reset(statement));
        check(sqlite3_clear_bindings(statement));
    }

    std::optional<std::array<double, 4>> envelope(const GEOSGeometry* shape) const {
        std::array<double, 4> result{};
        if (!GEOSGeom_getXMin_r(context_, shape, &result[0]) || !GEOSGeom_getXMax_r(context_, shape, &result[1]) ||
            !GEOSGeom_getYMin_r(context_, shape, &result[2]) || !GEOSGeom_getYMax_r(context_, shape, &result[3])) {
            return {};
        }
        return result;
    }

    GEOSContextHandle_t context_;
    std::stop_token stop_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr, sqlite3_close};
    Statement writeShape_{nullptr, sqlite3_finalize};
    Statement writeExtent_{nullptr, sqlite3_finalize};
    Statement query_{nullptr, sqlite3_finalize};
    Statement readShape_{nullptr, sqlite3_finalize};
    // Nearby hazards repeatedly hit the same depth bands. Keep a small,
    // bounded set of decoded areas and their lazy predicate indexes.
    std::array<std::optional<std::pair<sqlite3_int64, DepthArea>>, 8> recentAreas_;
};

class SurroundingDepths {
public:
    explicit SurroundingDepths(GEOSContextHandle_t context) : context_(context) {}

    void area(GeosGeometry shape, double minimum) {
        // A non-finite DRVAL1 cannot rank a depth band.
        if (std::isfinite(minimum)) {
            if (!spoolPath_.empty()) {
                if (indexed_) return;
                // Community charts commonly have no measured depth bands.
                if (!spool_) spool_ = std::make_unique<DepthSpool>(spoolPath_, context_, stop_);
                spool_->add(shape.get(), minimum);
            } else {
                areas_.emplace_back(std::move(shape), minimum);
            }
        }
    }

    void spillTo(const std::filesystem::path& path, std::stop_token stop) {
        spoolPath_ = path;
        stop_ = stop;
    }

    void completeIndex() {
        indexed_ = true;
    }

    void annotateSpilled(EncPoint& point, const GEOSGeometry* shape) {
        if (!spool_) return;
        if (const auto depth = spool_->deepest(shape)) annotate(point, *depth);
    }

    void hazard(GeosGeometry shape, std::size_t symbol) {
        hazards_.push_back({std::move(shape), symbol});
    }

    void apply(std::vector<EncPoint>& points) {
        if (!spoolPath_.empty()) {
            for (const auto& hazard : hazards_) {
                annotateSpilled(points[hazard.symbol], hazard.shape.get());
            }
            hazards_.clear();
            return;
        }
        if (areas_.empty() || hazards_.empty()) {
            return;
        }
        const auto destroy = [context = context_](GEOSSTRtree* tree) {
            GEOSSTRtree_destroy_r(context, tree);
        };
        std::unique_ptr<GEOSSTRtree, decltype(destroy)> tree(GEOSSTRtree_create_r(context_, 10), destroy);
        if (!tree) {
            throw std::runtime_error("Cannot create the depth-area spatial index");
        }
        for (auto& area : areas_) {
            GEOSSTRtree_insert_r(context_, tree.get(), area.shape.get(), &area);
        }
        std::vector<DepthArea*> candidates;
        for (const auto& hazard : hazards_) {
            candidates.clear();
            GEOSSTRtree_query_r(context_, tree.get(), hazard.shape.get(), collect, &candidates);
            // The deepest crossed band wins, so test the deepest candidates first
            // and stop at the first area the hazard enters.
            std::ranges::sort(candidates, std::ranges::greater{}, &DepthArea::minimum);
            const bool is_point = GEOSGeomTypeId_r(context_, hazard.shape.get()) == GEOS_POINT;
            for (auto* area : candidates) {
                if (!area->crosses(hazard.shape.get(), is_point)) {
                    continue;
                }
                annotate(points[hazard.symbol], area->minimum);
                break;
            }
        }
    }

private:
    static void annotate(EncPoint& point, double minimum) {
        std::array<char, 64> decimal;
        const auto result = std::to_chars(decimal.data(), decimal.data() + decimal.size(), minimum);
        if (result.ec == std::errc{}) {
            point.attributes.emplace_back("SURROUNDING_DEPTH", std::string(decimal.data(), result.ptr));
        }
    }

    struct Hazard { GeosGeometry shape; std::size_t symbol; };

    static void collect(void* item, void* user) {
        static_cast<std::vector<DepthArea*>*>(user)->push_back(static_cast<DepthArea*>(item));
    }

    GEOSContextHandle_t context_;
    std::vector<DepthArea> areas_;
    std::vector<Hazard> hazards_;
    std::filesystem::path spoolPath_;
    std::stop_token stop_;
    std::unique_ptr<DepthSpool> spool_;
    bool indexed_{};
};

class GeometryReader {
public:
    explicit GeometryReader(Projection projection, EncCellLayout* layout,
                            const Chart1Patterns* patterns, double metres_per_mm, double line_metres_per_mm,
                            const PortrayalSettings& settings, double safety_contour,
                            const ApproximateEdges& approximate_edges, const NodeQualities& node_qualities,
                            const EncSceneConsumer* consumer = nullptr,
                            const std::filesystem::path& workspace = {}, const EncTopology* topology = nullptr,
                            std::stop_token stop = {}, AreaGeometryCache* areaGeometry = nullptr,
                            EncOrigin origin = {})
        : projection_(projection), surrounding_depths_(geos_.context), layout_(layout),
          patterns_(patterns), metres_per_mm_(metres_per_mm), line_metres_per_mm_(line_metres_per_mm),
          settings_(settings),
          safety_contour_(safety_contour), approximate_edges_(approximate_edges),
          node_qualities_(node_qualities), consumer_(consumer), topology_(topology), stop_(stop),
          areaGeometry_(areaGeometry), origin_(origin) {
        if (consumer_) {
            areaBufferBytes_ = std::min<std::size_t>(consumer_->vertexBufferBytes / 5, 2ULL << 20);
            remainingBatchBytes_ = consumer_->vertexBufferBytes - areaBufferBytes_;
            area_triangle_file_ = workspace / "area-triangles";
            for (std::size_t i = 0; i < triangles_.size(); ++i) {
                triangles_[i].spillTo(workspace / ("triangle-pass-" + std::to_string(i)), &remainingBatchBytes_);
                lines_[i].spillTo(workspace / ("line-pass-" + std::to_string(i)), &remainingBatchBytes_);
                deferredTriangles_[i].spillTo(workspace / ("hazard-triangle-pass-" + std::to_string(i)), &remainingBatchBytes_);
                deferredLines_[i].spillTo(workspace / ("hazard-line-pass-" + std::to_string(i)), &remainingBatchBytes_);
            }
            strokes_.spillTo(workspace / "strokes", &remainingBatchBytes_);
            deferredStrokes_.spillTo(workspace / "hazard-strokes", &remainingBatchBytes_);
            surrounding_depths_.spillTo(workspace / "depth-areas.sqlite", stop);
        }
    }

    void indexDepthAreas(const OGRFeature& feature) {
        const auto minimum = number(feature, "DRVAL1");
        const auto* geometry = feature.GetGeometryRef();
        if (minimum && geometry && !geometry->IsEmpty()) addDepthArea(*geometry, *minimum);
    }

    void completeDepthIndex() { surrounding_depths_.completeIndex(); }

    void read_buoyage_systems(OGRLayer& layer) {
        layer.ResetReading();
        for (Feature feature(layer.GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer.GetNextFeature())) {
            read_buoyage_system(*feature);
        }
        layer.ResetReading();
    }

    void read_buoyage_system(const OGRFeature& feature) {
        const auto* geometry = feature.GetGeometryRef();
        if (geometry && !geometry->IsEmpty() && geometry->getDimension() == 2) {
            auto copy = std::unique_ptr<OGRGeometry>(geometry->clone());
            const auto system = static_cast<int>(number(feature, "MARSYS").value_or(0));
            if (copy) buoyage_systems_.emplace_back(system, std::move(copy));
        }
    }

    void read(std::string_view acronym, const OGRFeature& feature, const ChartFeature& object, EncStandard standard,
              std::uint32_t source_record) {
        current_feature_ = &object;
        areaDigest_.reset();
        polygonComponent_ = 0;
        current_standard_ = standard;
        source_record_ = source_record;
        const auto* geometry = feature.GetGeometryRef();
        if (!geometry || geometry->IsEmpty()) {
            return;
        }
        const auto primitive = static_cast<int>(number(feature, "PRIM").value_or(0));
        community_ = object.sourceType.starts_with("osea:");
        const auto communityAnchor = [&]() -> std::optional<XY> {
            if (object.sourceType == "osea:boundary") return std::nullopt;
            const auto* field = featureAttribute(object.sourceAttributes, "osea:anchor");
            const auto* anchor = field ? std::get_if<std::vector<std::int64_t>>(field) : nullptr;
            if (!anchor || anchor->size() != 2) return std::nullopt;
            return projection_((*anchor)[0] / 1e7, (*anchor)[1] / 1e7);
        };
        if (community_) {
            // OSEA supplies complementary, hole-preserving surface polygons.
            // Never infer depth, land or a second coastline from facility tags.
            if (object.scaleMinimum == 0 && (acronym == "UNSARE" || acronym == "LNDARE")) {
                const bool land = acronym == "LNDARE";
                // A dedicated palette token lets the fragment shader repeat
                // PRTSUR01 on water triangles only, at every zoom level.
                const auto fill = land ? chart_one_color("LANDA", patterns_) : paletteToken(communityWaterPaletteIndex);
                read_geometry(*geometry, acronym, feature, {.fill = fill, .pass = land ? Pass::land : Pass::water});
                return;
            }
            if (acronym.starts_with("osea:")) return; // Extension records remain inspectable.
            // OSM may supply only a label point or an axis for a feature
            // whose catalogue rule requires a surface. Keep the owner name
            // without drawing a fictitious area or a missing-symbol mark.
            const bool lockPoint = primitive == 1 && acronym == "LOKBSN";
            // These are names for loosely defined areas, not landmarks.
            // Keep them off the chart until the inner harbour is visible.
            const auto* placeTag = primitive == 1 && acronym == "LNDRGN"
                ? featureAttribute(object.sourceAttributes, "place") : nullptr;
            const auto place = placeTag ? attributeText(*placeTag) : std::string{};
            const bool localName = place == "locality" || place == "neighbourhood" || place == "quarter";
            const bool labelOnly = localName || acronym == "IslandGroup" ||
                (acronym == "LAKARE" && primitive < 3 && object.sourceType != "osea:boundary") ||
                (acronym == "SEAARE" && primitive == 2) ||
                (primitive == 1 && (acronym == "FAIRWY" || osea_route_area(acronym) ||
                                    acronym == "RIVERS" || acronym == "CANALS" || acronym == "Tideway" ||
                                    acronym == "DOCARE" || acronym == "RUNWAY" ||
                                    (acronym == "LNDELV" && !number(feature, "ELEVAT"))));
            if (labelOnly || lockPoint) {
                const auto position = communityAnchor();
                if (!position) return;
                if (lockPoint) {
                    add_chart_instruction(*position, feature, "SY(POSGEN04,0)", false, 0, {}, acronym);
                }
                const auto name = encoded_feature_name(text_field(feature, "OBJNAM"), text_field(feature, "NOBJNM"));
                if (!name.empty()) {
                    const PositionedText text{.label = name, .offset_y = lockPoint ? -3.51 : 0};
                    add_chart_instruction(*position, feature, catalogue_text_instruction(text),
                                          true, localName ? 22000 : 0, name, acronym);
                }
                return;
            }
            if ((oseaPointEquipment(object.type) && primitive > 1) || (acronym == "CRANES" && primitive == 2)) {
                // Use the point symbol for equipment on a structure or a crane
                // represented by the length of its boom.
                if (const auto position = communityAnchor()) {
                    auto mark = feature_point(*position, acronym, feature);
                    mark.attributes.emplace(mark.attributes.begin(), "PRIM", "1");
                    emitPoint(std::move(mark));
                }
                return;
            }
            if (primitive == 1 && !featureAttribute(object.sourceAttributes, "osea:anchor") &&
                acronym != "LIGHTS" && acronym != "RTPBCN" && acronym != "RADRFL") return;
        }
        if (!community_ && patterns_ && primitive >= 2 && primitive <= 3 && underwater_hazard(acronym)) {
            // Hazard portrayal needs the deepest surrounding depth over its full geometry.
            // Capture the geometry and anchor now, then style it after the depth index runs.
            const auto first = scene_.points.size();
            bufferPoints_ = true;
            read_geometry(*geometry, acronym, feature, {.surface_symbol = true});
            bufferPoints_ = false;
            const auto end = scene_.points.size();
            if (end != first) {
                Feature source(feature.Clone(), OGRFeature::DestroyFeature);
                if (!source) {
                    throw std::runtime_error("Could not retain S-57 hazard geometry");
                }
                deferred_hazards_.push_back({std::move(source), first, end, primitive});
            }
            if (consumer_) {
                surrounding_depths_.apply(scene_.points);
                const auto fallbackPoints = scene_.points.size();
                deferredPaint_ = true;
                bufferPoints_ = true;
                paint_deferred_hazards();
                bufferPoints_ = false;
                deferredPaint_ = false;
                for (std::size_t i = 0; i < scene_.points.size(); ++i) {
                    auto& point = scene_.points[i];
                    if (point.acronym.empty()) continue;
                    if (i >= fallbackPoints && consumer_->deferredPoint) consumer_->deferredPoint(std::move(point));
                    else consumer_->point(std::move(point));
                }
                scene_.points.clear();
            }
            return;
        }
        auto style = style_for(acronym, feature, patterns_, safety_contour_);
        if (patterns_ && acronym != "NEWOBJ") {
            style.fill = patterns_->palette.from_day(style.fill);
            style.edge = patterns_->palette.from_day(style.edge);
        }
        CatalogueCommands commands;
        ApproximateBoundary approximate;
        const bool safety_line = acronym == "DEPCNT" && number(feature, "VALDCO") == safety_contour_;
        // S-57 Group 1 provides continuous land/water coverage and the
        // safety contour remains available as the view scale changes.
        style.max_scale = safety_line || number(feature, "GRUP") == 1 ? 0 : feature_scale_limit(feature);
        const bool inlandWaterwayLine = acronym == "WTWAXS" || acronym == "WTWPRF";
        OseaBankDensity banks;
        if (community_ && object.sourceType == "osea:boundary") {
            if (acronym == "COALNE" && metres_per_mm_ >= 15 && metres_per_mm_ <= 200) {
                const auto measure = [&](const auto& self, const OGRGeometry& part) -> void {
                    if (wkbFlatten(part.getGeometryType()) == wkbLineString) {
                        const auto& curve = *part.toLineString();
                        if (curve.getNumPoints() < 2) return;
                        auto a = project(curve, 0);
                        for (int i = 1; i < curve.getNumPoints(); ++i) {
                            const auto b = project(curve, i);
                            if (finite(a) && finite(b)) banks.add(a, b);
                            a = b;
                        }
                    } else if (OGR_GT_IsSubClassOf(part.getGeometryType(), wkbGeometryCollection)) {
                        for (const auto* child : *part.toGeometryCollection()) self(self, *child);
                    }
                };
                measure(measure, *geometry);
                style.banks = &banks;
            }
            // A real polygon edge is a stroke, never a new point or curve
            // feature for a surface-only catalogue rule.
            if (acronym == "LNDARE" || acronym == "SEAARE" || acronym == "BUISGL") return;
            if (!style.edge) style.edge = chart_one_color("CHGRD", patterns_);
            if (acronym == "RESARE" || acronym == "TSSBND" || osea_route_area(acronym) ||
                acronym == "MooringArea" || acronym == "ACHARE") {
                style.edge = chart_one_color("CHMGD", patterns_);
                style.dashed = true;
                style.width_mm = 0.24;
            }
        } else if (community_ && primitive == 2 && osea_route_area(acronym)) {
            style.edge = chart_one_color("CHMGD", patterns_);
            style.pass = Pass::boundaries;
            style.dashed = acronym == "ISTZNE";
            style.width_mm = 0.24;
        } else if (community_ && primitive == 2 && acronym == "LOKBSN") {
            // Keep the lock axis without invoking the basin surface rule.
        } else if (community_ && primitive == 2 && (acronym == "CANALS" || acronym == "RIVERS")) {
            // OSM waterway axes run down the middle of the surface polygon.
            // Use a fine dotted line instead of drawing a second bank.
            style.edge = 0;
            style.catalogue_strokes.push_back(simple_stroke("dot,0.20,CHGRD"));
        } else if (community_ && primitive == 2 && acronym == "ROADWY") {
            // A 0.64 mm road at 1:22,000 covers 14 m of waterfront. Draw
            // local street centrelines as thin lines, keeping wider strokes
            // for motorways and major roads only.
            const auto category = number(feature, "CATROD");
            if (category == 1 || category == 2) {
                style.catalogue_strokes.push_back(simple_stroke(
                    category == 1 ? "solid,0.28,CHGRD" : "solid,0.20,CHGRD"));
            } else {
                style.edge = chart_one_color("CHGRD", patterns_);
            }
        } else if (community_ && primitive == 2 &&
                   (acronym == "FERYRT" || acronym == "RECTRC" || acronym == "NAVLNE" ||
                    acronym == "FAIRWY" || acronym == "RESARE" || acronym == "SMCFAC" ||
                    acronym == "HRBFAC" || acronym == "MooringArea" || acronym == "ACHARE" || acronym == "AIRARE")) {
            // OSM often has only a centreline, and several ferry variants
            // can share that line. Avoid repeated ship and direction motifs.
            const bool zone = acronym == "RESARE" || acronym == "MooringArea" || acronym == "ACHARE";
            if (acronym == "FERYRT" || acronym == "RECTRC" || acronym == "NAVLNE" || zone) {
                style.edge = chart_one_color(zone ? "CHMGD" : "CHGRD", patterns_);
                style.dashed = true;
                style.width_mm = 0.2;
            } else {
                style.edge = chart_one_color("CHGRD", patterns_);
            }
        } else if (community_ && primitive == 3 &&
                   (acronym == "TSSBND" || acronym == "BUISGL" || acronym == "CBLSUB")) {
            // The boundary has its own line record. Plain building footprints
            // need only the simple palette fill.
        } else if (patterns_ && (inlandWaterwayLine || acronym == "HRBBSN")) {
            // Inland ENC 2.4 line and area lookups leave depth fills to their own objects.
            style.catalogue_strokes.push_back(simple_stroke(inlandWaterwayLine ? "dot,0.32,CHGRD" : "dash,0.32,CHGRF"));
        } else if (patterns_ && patterns_->geometry_portrayal && primitive >= 2 && primitive <= 3 &&
                   acronym != "NEWOBJ" && acronym != "M_NSYS" && !underwater_hazard(acronym)) {
            auto attributes = feature_point({0, 0}, acronym, feature);
            resolve_catalogue_style(attributes, primitive, commands, style, safety_line);
            if (acronym == "COALNE" || acronym == "DEPCNT") {
                approximate = approximate_boundary(feature, attributes, primitive, safety_line);
                style.approximate_boundary = approximate.strokes.empty() ? nullptr : &approximate;
            }
        }
        if (patterns_ && safety_line) {
            // The S-101 depth-area rule emits DEPSC on the shared safety edge.
            // For an explicitly encoded contour, the S-57 line supplies that edge.
            if (style.catalogue_strokes.empty()) {
                style.catalogue_strokes.push_back({.color = "DEPSC", .width = 0.64, .dashes = {}, .symbols = {}});
            } else {
                for (auto& stroke : style.catalogue_strokes) {
                    stroke.color = "DEPSC";
                    stroke.width = 0.64;
                    stroke.max_scale = 0;
                }
            }
            style.edge = 0;
        }
        const bool coastalName = community_ && (acronym == "MooringArea" || acronym == "FORSTC" ||
            acronym == "AIRARE" || acronym == "Tideway" || acronym == "RUNWAY" || acronym == "LOKBSN");
        const auto name = !settings_.chart_one && primitive >= 2 && primitive <= 3 &&
                                  (geographic_name_class(acronym) || coastalName)
            ? encoded_feature_name(text_field(feature, "OBJNAM"), text_field(feature, "NOBJNM"))
            : std::string{};
        // PositionedText borrows its label through geometry processing and
        // instruction generation, including any repeated placement anchors.
        const auto berth_name = acronym == "ACHBRT" ? "Nr " + name : std::string{};
        const auto placeText = [&] {
            PositionedText name_text{.label = name, .offset_y = 0};
            bool has_catalogue_style = false;
            std::erase_if(style.catalogue_text, [&](const PositionedText& text) {
                if (text.depth_unit != SoundingUnit::any) return false;
                const auto label = encoded_feature_name(text.label);
                if (label != name && (berth_name.empty() || label != berth_name)) return false;
                if (!has_catalogue_style) {
                    name_text = text;
                    name_text.label = label == name ? name : berth_name;
                    has_catalogue_style = true;
                }
                return true;
            });
            if (!has_catalogue_style && (acronym == "ACHARE" || acronym == "SEAARE")) {
                name_text.font_size = 8;
            }
            return name_text;
        };
        if (community_ && primitive >= 2) {
            // Clipped fragments share one pre-clip anchor. Draw the geometry
            // of every fragment but place the assembly only in its owner.
            if (const auto position = communityAnchor()) {
                if (!name.empty()) {
                    // Use the same collision-aware geographic labels as ENC.
                    // A shared tile anchor produces one label at a seam.
                    const auto text = placeText();
                    add_chart_instruction(*position, feature, catalogue_text_instruction(text),
                                          true, text.max_scale, name, acronym);
                }
                catalogue_marks(*position, feature, style, acronym);
                if (style.surface_symbol || underwater_hazard(acronym)) {
                    symbol(*position, acronym, feature, GeosGeometry(nullptr, GeosDeleter{geos_.context}));
                }
            }
            style.catalogue_symbols.clear();
            style.catalogue_text.clear();
            style.surface_symbol = false;
            if (primitive == 3) {
                style.edge = 0;
                style.complex_line = {};
                style.catalogue_strokes.clear();
                // Named lakes, rivers and basins overlay the authoritative
                // OSEA surface. A shallow-water fill here masks PRTSUR01
                // and suggests a depth the community data does not supply.
                if (acronym == "LNDARE" || acronym == "LAKARE" || acronym == "RIVERS" ||
                    acronym == "CANALS" || acronym == "DOCARE" || acronym == "LOKBSN") {
                    style.fill = 0;
                    style.pattern_fill = {};
                    style.catalogue_fills.clear();
                }
            }
            read_geometry(*geometry, acronym, feature, style, false);
            return;
        }
        if (name.empty()) {
            read_geometry(*geometry, acronym, feature, style);
            return;
        }

        PlaceName placement;
        style.place_name = &placement;
        const auto name_text = placeText();
        read_geometry(*geometry, acronym, feature, style);
        if (placement.anchor) {
            const auto instruction = catalogue_text_instruction(name_text);
            add_chart_instruction(*placement.anchor, feature, instruction, true, name_text.max_scale, name, acronym);
            for (const auto anchor : placement.repeats) {
                add_chart_instruction(anchor, feature, instruction, true, name_text.max_scale, name, acronym);
            }
        }
    }

    void add_safety_boundary(const OGRLineString& source, bool dashed) {
        source_record_ = 0; // Derived from the boundary of several depth areas.
        auto stroke = simple_stroke(dashed ? "dash,0.64,DEPSC" : "solid,0.64,DEPSC");
        line_stroke(source, stroke, 0);
    }

    void inspect(std::string_view source_cell, std::string_view acronym, const OGRFeature& feature,
                 bool include_extent = false) {
        const auto* geometry = feature.GetGeometryRef();
        if (!geometry || geometry->IsEmpty()) {
            return;
        }
        std::unique_ptr<OGRGeometry> projected(geometry->clone());
        if (!projected) {
            return;
        }
        ProjectFeature visitor(projection_);
        projected->accept(&visitor);
        if (!visitor.valid) {
            return;
        }
        OGREnvelope envelope;
        projected->getEnvelope(&envelope);
        if (include_extent) {
            geometry_bounds_.include({envelope.MinX, envelope.MinY});
            geometry_bounds_.include({envelope.MaxX, envelope.MaxY});
        }
        FeatureInfo info;
        info.bounds = {static_cast<float>(envelope.MinX), static_cast<float>(envelope.MinY),
                       static_cast<float>(envelope.MaxX), static_cast<float>(envelope.MaxY)};
        info.max_scale = feature_scale_limit(feature);
        info.dimension = static_cast<std::uint8_t>(std::clamp(projected->getDimension(), 0, 2));
        info.acronym = acronym;
        info.source_cell = source_cell;
        if (const auto name = feature.GetFieldIndex("OBJNAM"); name >= 0 && feature.IsFieldSetAndNotNull(name)) {
            info.name = feature.GetFieldAsString(name);
        }
        constexpr std::size_t attribute_limit = 32 * 1024;
        for (int i = 0; i < feature.GetFieldCount(); ++i) {
            if (!feature.IsFieldSetAndNotNull(i) || empty_number(feature, i)) {
                continue;
            }
            const std::string_view name = feature.GetFieldDefnRef(i)->GetNameRef();
            if (name == "RCID" || name == "GRUP" || name == "OBJL" || name == "PRIM" ||
                name == "RVER" || name == "AGEN" || name == "FIDN" || name == "FIDS" || name == "FFPT_RIND" ||
                name == "NAME_RCNM" || name == "NAME_RCID" || name == "ORNT" || name == "USAG" || name == "MASK") {
                continue;
            }
            const auto value = legacy_text(feature, i);
            if (!value.empty() && value.size() + info.attributes.size() + 128 <= attribute_limit) {
                info.attributes += feature_attribute(name, value);
                info.attributes += '\n';
            }
        }
        info.geometry.resize(projected->WkbSize());
        if (projected->exportToWkb(wkbNDR, info.geometry.data()) == OGRERR_NONE) {
            scene_.features.push_back(std::move(info));
        }
    }

    void include_coverage(const OGRGeometry& geometry, int category) {
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPolygon: {
            const auto& polygon = *geometry.toPolygon();
            if (category == 1) {
                const auto* ring = polygon.getExteriorRing();
                for (int i = 0; ring && i < ring->getNumPoints(); ++i) {
                    const auto point = project(*ring, i);
                    if (finite(point)) {
                        coverage_.include(point);
                    }
                }
            }
            if ((layout_ || (consumer_ && consumer_->coverage)) && (category == 1 || category == 2)) {
                record_coverage(polygon, category == 1);
            }
            break;
        }
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            for (const auto* part : *geometry.toGeometryCollection()) {
                include_coverage(*part, category);
            }
            break;
        default:
            break;
        }
    }

    EncScene finish(std::stop_token stop = {}) && {
        std::move(waterwayNames_).finish([&](EncPoint point, float scale) {
            checkPortrayalStop(stop);
            point.attributes.emplace_back("PORTRAYAL_RULE_SCALE", std::to_string(scale));
            point.attributes.emplace_back("SCAMIN", std::to_string(scale));
            emitPoint(std::move(point));
        });
        if (!consumer_) {
            // Depth areas and hazard shapes are no longer needed once the
            // catalogue's surrounding-depth attributes have been derived.
            auto depths = std::move(surrounding_depths_);
            depths.apply(scene_.points);
        }
        if (!consumer_) paint_deferred_hazards();
        if (geometry_bounds_.empty()) {
            throw NoDrawableGeometry();
        }
        scene_.bounds = coverage_.empty() ? geometry_bounds_.frame() : coverage_.frame();
        if (layout_) {
            layout_->geometry_bounds = geometry_bounds_.frame();
        }
        if (consumer_) {
            checkPortrayalStop(stop);
            for (std::size_t i = 0; i < triangles_.size(); ++i) {
                triangles_[i].replay(consumer_->triangles, stop);
                deferredTriangles_[i].replay(consumer_->triangles, stop);
            }
            static_assert(AreaGeometryCache::chunkVertices % 6 == 0);
            const auto& strokeSink = consumer_->strokes ? consumer_->strokes : consumer_->triangles;
            strokes_.replay(strokeSink, stop);
            deferredStrokes_.replay(strokeSink, stop);
            if (consumer_->beginLines) {
                checkPortrayalStop(stop);
                consumer_->beginLines();
                checkPortrayalStop(stop);
            }
            for (std::size_t i = 0; i < lines_.size(); ++i) {
                lines_[i].replay(consumer_->lines, stop);
                deferredLines_[i].replay(consumer_->lines, stop);
            }
            checkPortrayalStop(stop);
        } else {
            scene_.triangles = flatten(triangles_, strokes_.take());
            scene_.lines = flatten(lines_);
        }
        if (patterns_) {
            std::clog << "S-101 geometry portrayal used " << catalogue_geometries_ << " catalogue rules, "
                      << fallback_geometries_ << " fallback geometries";
            if (!fallback_classes_.empty()) {
                std::vector<std::string> classes(fallback_classes_.begin(), fallback_classes_.end());
                std::ranges::sort(classes);
                std::clog << " (";
                for (std::size_t index = 0; index < classes.size(); ++index) {
                    std::clog << (index == 0 ? "" : ", ") << classes[index];
                }
                std::clog << ')';
            }
            std::clog << '\n';
        }
        if (rejected_polygons_ != 0) {
            std::clog << "Skipped fill for " << rejected_polygons_
                      << " S-57 area(s) GEOS could not triangulate\n";
        }
        return std::move(scene_);
    }

private:
    using Batches = std::array<VertexBatch, static_cast<std::size_t>(Pass::count)>;

    struct DeferredHazard {
        Feature feature;
        std::size_t first_point;
        std::size_t end_point;
        int primitive;
    };

    void addDepthArea(const OGRGeometry& geometry, double minimum) {
        const auto kind = wkbFlatten(geometry.getGeometryType());
        if (kind == wkbMultiPolygon || kind == wkbGeometryCollection) {
            for (const auto* part : *geometry.toGeometryCollection()) addDepthArea(*part, minimum);
            return;
        }
        if (kind != wkbPolygon) return;
        auto projected = projectPolygon(*geometry.toPolygon());
        if (!projected) return;
        const auto ctx = geos_.context;
        auto shape = GeosGeometry(projected->exportToGEOS(ctx), GeosDeleter{ctx});
        if (!shape) return;
        if (GEOSisValid_r(ctx, shape.get()) != 1) {
            if (auto repaired = GeosGeometry(GEOSMakeValid_r(ctx, shape.get()), GeosDeleter{ctx})) {
                shape = std::move(repaired);
            }
        }
        surrounding_depths_.area(std::move(shape), minimum);
    }

    ApproximateBoundary approximate_boundary(const OGRFeature& source, const EncPoint& source_attributes,
                                             int primitive, bool safety_line = false) {
        ApproximateBoundary result;
        result.segments = linked_approximate_segments(source, approximate_edges_, topology_);
        if (result.segments.empty()) return result;
        // One official rule evaluation supplies the stroke for all of the
        // approximate segments. Retain normal placement and fills on the whole feature.
        auto attributes = source_attributes;
        attributes.attributes.emplace_back("QUAPOS", "4");
        const auto category = number(source, "CATOBS");
        if (attributes.acronym == "OBSTRN" && primitive == 3 && category == 7) {
            if (const auto stroke = patterns_->parsed().lines.find("LOWACC41"); stroke != patterns_->parsed().lines.end()) {
                result.strokes = stroke->second;
            }
        } else {
            // The OBSTRN07 curve rule supplies the low-accuracy variants for
            // an obstruction perimeter or a standalone obstruction line.
            const auto stroke_primitive = attributes.acronym == "OBSTRN" && primitive == 3 ? 2 : primitive;
            const auto commands = patterns_->geometry_portrayal->commands(attributes, stroke_primitive);
            result.strokes = expand_catalogue_commands(*patterns_, commands, Pass::boundaries, false, false)
                                 .catalogue_strokes;
        }
        if (safety_line) {
            for (auto& stroke : result.strokes) {
                stroke.color = "DEPSC";
                stroke.width = 0.64;
                stroke.max_scale = 0;
            }
        }
        return result;
    }

    void resolve_catalogue_style(const EncPoint& feature, int primitive, CatalogueCommands& commands,
                                 Style& style, bool safety_line = false) {
        try {
            const auto expand = [&](std::size_t index, SoundingUnit unit) {
                return expand_catalogue_commands(*patterns_, commands[index], style.pass,
                    settings_.shallow_pattern, settings_.show_contour_labels || safety_line, unit);
            };
            bool uses_depth = false;
            const auto primary = patterns_->runtimeDepthUnits ? std::optional{SoundingUnit::metres} : std::nullopt;
            auto& rules = *patterns_->geometry_portrayal;
            commands.front() = rules.commands(feature, primitive, primary, &uses_depth);
            auto resolved = expand(0, primary.value_or(SoundingUnit::any));
            const auto depth_mark = [](const auto& mark) { return mark.depth_unit == SoundingUnit::metres; };
            if (uses_depth && (std::ranges::any_of(resolved.catalogue_symbols, depth_mark) ||
                               std::ranges::any_of(resolved.catalogue_text, depth_mark))) {
                for (std::size_t i = 1; i < soundingUnits.size(); ++i) {
                    const auto unit = soundingUnits[i];
                    commands[i] = rules.commands(feature, primitive, unit);
                    const auto alternate = expand(i, unit);
                    for (const auto& mark : alternate.catalogue_symbols) {
                        if (mark.depth_unit == unit) resolved.catalogue_symbols.push_back(mark);
                    }
                    for (const auto& text : alternate.catalogue_text) {
                        if (text.depth_unit == unit) resolved.catalogue_text.push_back(text);
                    }
                }
            }
            if (resolved.fill || !resolved.catalogue_strokes.empty() || !resolved.catalogue_fills.empty() ||
                !resolved.catalogue_symbols.empty() || !resolved.catalogue_text.empty()) {
                ++catalogue_geometries_;
            } else if (style.fill || style.edge || style.surface_symbol) {
                ++fallback_geometries_;
                fallback_classes_.insert(feature.acronym);
            }
            if (resolved.fill || !resolved.catalogue_strokes.empty() || !resolved.catalogue_fills.empty()) {
                if (resolved.fill) {
                    style.fill = resolved.fill;
                    style.fill_max_scale = resolved.fill_max_scale;
                }
                style.edge = 0;
                style.complex_line = {};
                style.dashed = false;
                style.pattern_fill = {};
                style.catalogue_strokes = std::move(resolved.catalogue_strokes);
                style.catalogue_fills = std::move(resolved.catalogue_fills);
            }
            if (!resolved.catalogue_symbols.empty()) {
                style.surface_symbol = false;
                style.catalogue_symbols = std::move(resolved.catalogue_symbols);
            }
            style.catalogue_text = std::move(resolved.catalogue_text);
        } catch (const std::runtime_error& error) {
            if (unsupported_geometry_rules_.insert(feature.acronym).second) {
                std::clog << "S-101 geometry rule " << feature.acronym << ": " << error.what() << '\n';
            }
        }
    }

    void paint_deferred_hazards() {
        for (const auto& hazard : deferred_hazards_) {
            const auto& source = *hazard.feature;
            const auto acronym = scene_.points[hazard.first_point].acronym;
            source_record_ = scene_.points[hazard.first_point].source_record;
            auto style = style_for(acronym, source, patterns_, safety_contour_);
            style.max_scale = feature_scale_limit(source);
            style.edge = patterns_->palette.from_day(style.edge);
            // Apply the catalogue with the data-derived surrounding-depth attribute.
            // Keeping an old representative point remains the fallback if the rule
            // returns neither a symbol nor a numerical label for this geometry.
            CatalogueCommands commands;
            ApproximateBoundary approximate;
            if (patterns_->geometry_portrayal) {
                resolve_catalogue_style(scene_.points[hazard.first_point], hazard.primitive, commands, style);
                approximate = approximate_boundary(source, scene_.points[hazard.first_point], hazard.primitive);
                style.approximate_boundary = approximate.strokes.empty() ? nullptr : &approximate;
            }
            style.surface_symbol = false;
            read_geometry(*source.GetGeometryRef(), acronym, source, style, false);
            if (!style.catalogue_symbols.empty() || !style.catalogue_text.empty()) {
                for (auto i = hazard.first_point; i < hazard.end_point; ++i) {
                    scene_.points[i].acronym.clear();
                }
            }
        }
        if (!deferred_hazards_.empty()) {
            deferred_hazards_.clear();
            if (!consumer_) std::erase_if(scene_.points, [](const EncPoint& point) { return point.acronym.empty(); });
        }
    }

    void record_coverage(const OGRPolygon& source, bool included) {
        OGRPolygon projected;
        const auto* exterior = source.getExteriorRing();
        if (!exterior || !add_projected_ring(projected, *exterior, true)) {
            throw std::runtime_error("Invalid S-57 coverage boundary");
        }
        for (int i = 0; i < source.getNumInteriorRings(); ++i) {
            if (!add_projected_ring(projected, *source.getInteriorRing(i), true)) {
                throw std::runtime_error("Invalid S-57 coverage hole");
            }
        }
        std::vector<std::uint8_t> bytes(projected.WkbSize());
        const OGRGeometry& geometry = projected;
        if (geometry.exportToWkb(wkbNDR, bytes.data()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot encode S-57 coverage geometry");
        }
        if (consumer_ && consumer_->coverage) consumer_->coverage(included, bytes);
        else if (layout_) (included ? layout_->data_coverage : layout_->no_data_coverage).push_back(std::move(bytes));
    }

    static std::vector<ChartVertex> flatten(Batches& batches, std::vector<ChartVertex> strokes = {}) {
        std::size_t count = strokes.size();
        for (const auto& batch : batches) count += batch.size();
        if (strokes.size() == count) return strokes;
        std::vector<ChartVertex> output;
        output.reserve(count);
        for (auto& batch : batches) {
            auto vertices = batch.take();
            output.insert(output.end(), vertices.begin(), vertices.end());
        }
        output.insert(output.end(), strokes.begin(), strokes.end());
        return output;
    }

    XY project(const OGRLineString& geometry, int index) const {
        return projection_(geometry.getX(index), geometry.getY(index));
    }

    void read_geometry(const OGRGeometry& geometry, std::string_view acronym,
                       const OGRFeature& feature, const Style& style, bool collect_hazards = true) {
        switch (wkbFlatten(geometry.getGeometryType())) {
        case wkbPoint:
            point(*geometry.toPoint(), acronym, feature);
            break;
        case wkbLineString:
            line(*geometry.toLineString(), style);
            if (collect_hazards && underwater_hazard(acronym)) {
                hazard_line(*geometry.toLineString(), acronym, feature);
            }
            if (!style.catalogue_symbols.empty() || !style.catalogue_text.empty() || style.place_name) {
                OGRLineString projected;
                const auto& curve = *geometry.toLineString();
                for (int index = 0; index < curve.getNumPoints(); ++index) {
                    const auto coordinate = project(curve, index);
                    if (finite(coordinate)) {
                        projected.addPoint(coordinate.x, coordinate.y);
                    }
                }
                OGRPoint middle;
                if (projected.getNumPoints() >= 2) {
                    const auto length = projected.get_Length();
                    projected.Value(length * 0.5, &middle);
                    const XY center{middle.getX(), middle.getY()};
                    if (style.place_name && style.place_name->consider(center, length) &&
                        (acronym == "FAIRWY" || acronym == "WTWAXS")) {
                        const auto spacing = fairway_label_spacing_mm * metres_per_mm_;
                        const auto sections = fairway_sections(length, spacing);
                        for (int section = 0; sections > 1 && section < sections; ++section) {
                            OGRPoint alternate;
                            projected.Value(length * (section + 0.5) / sections, &alternate);
                            style.place_name->repeat({alternate.getX(), alternate.getY()}, spacing);
                        }
                    }
                    catalogue_marks(center, feature, style, acronym);
                }
            }
            break;
        case wkbPolygon:
            polygon(*geometry.toPolygon(), acronym, feature, style);
            break;
        case wkbMultiPoint:
        case wkbMultiLineString:
        case wkbMultiPolygon:
        case wkbGeometryCollection:
            for (const auto* part : *geometry.toGeometryCollection()) {
                read_geometry(*part, acronym, feature, style, collect_hazards);
            }
            break;
        default:
            break;
        }
    }

    void point(const OGRPoint& geometry, std::string_view acronym, const OGRFeature& feature) {
        const auto position = projection_(geometry.getX(), geometry.getY());
        if (!finite(position) || geometry.IsEmpty()) {
            return;
        }
        if (acronym == "SOUNDG") {
            const double depth = geometry.Is3D() ? geometry.getZ()
                : number(feature, "DEPTH").value_or(std::numeric_limits<double>::quiet_NaN());
            if (std::isfinite(depth) && std::abs(depth) <= 100'000) {
                geometry_bounds_.include(position);
                Sounding sounding{.x = static_cast<float>(position.x), .y = static_cast<float>(position.y),
                    .depth = static_cast<float>(depth),
                    .max_scale = feature_scale_limit(feature), .source_record = source_record_,
                    .native_s101 = current_standard_ == EncStandard::s101,
                    .shoalerThanDepthArea = number(feature, "EXPSOU") == 2};
                if (const auto scale = number(feature, "SCAMIN");
                    scale && *scale >= 1 && *scale < 2'147'483'647 && std::trunc(*scale) == *scale) {
                    sounding.sourceScale = static_cast<std::uint32_t>(*scale);
                }
                if (patterns_) {
                    sounding.vertical_quality = list_flags(feature, "QUASOU");
                    sounding.vertical_technique = list_flags(feature, "TECSOU");
                    sounding.status = list_flags(feature, "STATUS");
                    sounding.horizontal_quality = linked_node_quality(feature, node_qualities_, topology_);
                }
                if (consumer_) consumer_->sounding(sounding);
                else scene_.soundings.push_back(sounding);
            }
            return;
        }
        GeosGeometry shape(nullptr, GeosDeleter{geos_.context});
        if (underwater_hazard(acronym)) {
            shape.reset(GEOSGeom_createPointFromXY_r(geos_.context, position.x, position.y));
        }
        symbol(position, acronym, feature, std::move(shape));
    }

    EncPoint feature_point(XY position, std::string_view acronym, const OGRFeature& feature) const {
        EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y),
                       std::string(acronym), {}};
        point.safety_contour = safety_contour_;
        point.native_s101 = current_standard_ == EncStandard::s101;
        point.source_record = source_record_;
        if (current_feature_ && !current_feature_->type.starts_with("InlandEncObject:")) {
            point.s101_type = current_feature_->type;
        }
        if (point.native_s101 && current_feature_) {
            const auto& attributes = current_feature_->sourceAttributes;
            const auto field = [&](std::string_view code) {
                const auto* value = featureAttribute(attributes, code);
                return value ? attributeText(*value) : std::string{};
            };
            if (current_feature_->sourceType.starts_with("osea:")) {
                point.attributes.emplace_back("PORTRAYAL_FEATURE_ID", current_feature_->sourceId);
                point.attributes.emplace_back("PORTRAYAL_OSEA", "1");
                // A lighthouse can be owned by a lateral or special-purpose
                // beacon. Check the site tags before promoting its support.
                if (current_feature_->scaleMinimum >= 5'000'000 &&
                    (acronym == "LNDMRK" || acronym == "BUISGL" || acronym.starts_with("BCN"))) {
                    const auto type = field("seamark:type");
                    if (type == "light_major" || type == "lighthouse" || field("man_made") == "lighthouse" ||
                        field("building") == "lighthouse" || field("seamark:landmark:category") == "lighthouse") {
                        point.attributes.emplace_back("PORTRAYAL_LIGHTHOUSE", "1");
                    }
                }
                if ((acronym == "BRIDGE" || acronym == "DAMCON") && number(feature, "PRIM") == 1) {
                    point.s101_type.clear(); // Use the point landmark conversion for these structures.
                }
                if (current_feature_->type == "LightSectored") {
                    point.attributes.emplace_back("PORTRAYAL_SECTOR_GROUP",
                        current_feature_->sourceId.substr(0, current_feature_->sourceId.find('/')));
                }
            }
            const auto agency = field("producingAgency");
            const auto id = field("featureIdentificationNumber");
            const auto subdivision = field("featureIdentificationSubdivision");
            if (!agency.empty() && !id.empty() && !subdivision.empty()) {
                point.attributes.emplace_back("PORTRAYAL_FEATURE_ID", agency + ':' + id + ':' + subdivision);
            }
            if (acronym == "LIGHTS" && !number(feature, "VALNMR")) {
                // Sector ranges can be nested in the S-101 complex attribute.
                double nominalRange = 0;
                for (const auto& attribute : current_feature_->attributes) {
                    if (!attribute.code.starts_with("sectorCharacteristics") ||
                        attribute.code.find(".valueOfNominalRange") == std::string::npos) continue;
                    const auto value = attributeText(attribute.value());
                    const auto range = numeric_token(value);
                    if (range && std::isfinite(*range) && *range > 0 && *range <= 100) {
                        nominalRange = std::max(nominalRange, *range);
                    }
                }
                if (nominalRange > 0) point.attributes.emplace_back("PORTRAYAL_NOMINAL_RANGE", std::to_string(nominalRange));
            }
            const auto& links = current_feature_->links;
            const auto isStructure = [](const FeatureLink& link) {
                return link.kind == RecordKind::feature && link.association == "StructureEquipment" &&
                       link.role == "structure" && !link.targetId.empty();
            };
            const auto structure = std::ranges::find_if(links, isStructure);
            if (structure != links.end() && std::ranges::count_if(links, isStructure) == 1) {
                point.attributes.emplace_back("PORTRAYAL_ASSOCIATED_SUPPORT", structure->targetId);
            }
        }
        for (int i = 0; i < feature.GetFieldCount(); ++i) {
            std::string_view name = feature.GetFieldDefnRef(i)->GetNameRef();
            const bool explicitly_empty = feature.IsFieldNull(i) ||
                (feature.IsFieldSetAndNotNull(i) && empty_number(feature, i));
            if (!feature.IsFieldSetAndNotNull(i) || explicitly_empty) {
                // An explicitly unknown opening clearance is distinct from an unbounded span.
                if (acronym == "BRIDGE" && name == "VERCOP" && explicitly_empty) {
                    point.attributes.emplace_back(name, std::string{});
                }
                continue;
            }
            if (name == "RCID" || name == "GRUP" || name == "OBJL" ||
                name == "RVER" || name == "AGEN" || name == "FIDN" || name == "FIDS" ||
                name == "FFPT_RIND" || name == "NAME_RCNM" || name == "NAME_RCID" ||
                name == "ORNT" || name == "USAG" || name == "MASK") {
                continue;
            }
            // Inland S-57 spells this attribute in lowercase. The shared
            // Bridge rule uses it to select a fixed or opening span.
            if (acronym == "BRIDGE" && name == "catbrg") name = "CATBRG";
            point.attributes.emplace_back(name, legacy_text(feature, i));
        }
        if (settings_.chart_one) {
            point.attributes.emplace_back("PORTRAYAL_METRES_PER_MM", std::to_string(metres_per_mm_));
        }
        if (acronym == "NEWOBJ" && (topology_ || !buoyage_systems_.empty())) {
            const auto* geometry = feature.GetGeometryRef();
            if (geometry && wkbFlatten(geometry->getGeometryType()) == wkbPoint) {
                const auto system = topology_ ? topology_->buoyageSystem(*geometry->toPoint())
                                              : legacyBuoyageSystem(*geometry);
                if (system == 1 || system == 2) {
                    point.attributes.emplace_back("PORTRAYAL_BUOYAGE_SYSTEM", std::to_string(*system));
                }
            }
        }
        if (acronym == "LIGHTS" && current_standard_ == EncStandard::s57) {
            const auto typeIndex = feature.GetFieldIndex("NAME_RCNM");
            const auto idIndex = feature.GetFieldIndex("NAME_RCID");
            if (typeIndex < 0 || idIndex < 0) return point;
            int types_count{}, ids_count{};
            const auto* types = feature.GetFieldAsIntegerList(typeIndex, &types_count);
            const auto* ids = feature.GetFieldAsIntegerList(idIndex, &ids_count);
            if (types_count == 1 && ids_count == 1 && types[0] == 110 && ids[0] > 0) {
                point.attributes.emplace_back("PORTRAYAL_LIGHT_NODE", std::to_string(ids[0]));
            }
        }
        return point;
    }

    std::optional<int> legacyBuoyageSystem(const OGRGeometry& geometry) const {
        std::optional<int> system;
        for (const auto& [category, area] : buoyage_systems_) {
            if (!area->Intersects(&geometry)) continue;
            if (system && *system != category) return {};
            system = category;
        }
        return system;
    }

    void symbol(XY position, std::string_view acronym, const OGRFeature& feature, GeosGeometry shape) {
        geometry_bounds_.include(position);
        auto point = feature_point(position, acronym, feature);
        if (shape) {
            if (consumer_) surrounding_depths_.annotateSpilled(point, shape.get());
            else surrounding_depths_.hazard(std::move(shape), scene_.points.size());
        }
        emitPoint(std::move(point));
    }

    void emitPoint(EncPoint point) {
        if (consumer_ && !bufferPoints_) consumer_->point(std::move(point));
        else scene_.points.push_back(std::move(point));
    }

    void add_chart_instruction(XY position, const OGRFeature& feature, std::string instruction,
                               bool catalogue_text = false, float max_scale = 0,
                               std::string_view place_name = {}, std::string_view place_class = {},
                               SoundingUnit depth_unit = SoundingUnit::any, bool display_base = false,
                               bool unbounded_base = false) {
        EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y), "NEWOBJ", {}};
        point.source_record = source_record_;
        point.native_s101 = current_standard_ == EncStandard::s101;
        point.attributes.emplace_back("SYMINS", std::move(instruction));
        if (catalogue_text) {
            point.attributes.emplace_back("S101_TEXT", "1");
        }
        if (depth_unit != SoundingUnit::any) {
            point.attributes.emplace_back("S101_DEPTH_UNIT", std::to_string(static_cast<unsigned>(depth_unit)));
        }
        if (!place_name.empty()) point.attributes.emplace_back("ENC_PLACE_NAME", place_name);
        if (!place_class.empty()) point.attributes.emplace_back("ENC_PLACE_CLASS", place_class);
        point.attributes.emplace_back("PORTRAYAL_SOURCE_SCALE", std::to_string(number(feature, "SCAMIN").value_or(0)));
        if (community_) {
            point.attributes.emplace_back("PORTRAYAL_OSEA", "1");
            unbounded_base = false;
            // Keep local captions at harbour scale. Named geography already
            // carries a producer scale based on the feature's extent.
            if (catalogue_text && place_name.empty()) max_scale = stricter_scale_limit(max_scale, 22000);
            // Several carriageways and footpaths can share a single crossing.
            // Space only their names. Clearance text and symbols stay independent.
            bool spaceName = place_class == "BRIDGE" || place_class == "LOKBSN" ||
                place_class == "FAIRWY" || place_class == "LAKARE" || place_class == "DOCARE" ||
                place_class == "HRBARE" || place_class == "HRBBSN" || osea_route_area(place_class);
            // Length alone can promote an entire drainage network. Keep
            // mapped navigation routes eligible at their published scales.
            if (catalogue_text && current_feature_ &&
                (place_class == "RIVERS" || place_class == "CANALS" || place_class == "SEAARE")) {
                const auto& tags = current_feature_->sourceAttributes;
                const auto tag = [&](const char* key) {
                    const auto* v = featureAttribute(tags, key);
                    return v ? attributeText(*v) : std::string{};
                };
                const auto access = [&](const char* key) {
                    const auto value = tag(key);
                    return value == "yes" || value == "designated" || value == "permissive";
                };
                if (!featureAttribute(tags, "seamark:type") && !access("boat") && !access("ship") &&
                    !access("motorboat")) {
                    if (tag("waterway") == "stream") max_scale = stricter_scale_limit(max_scale, 15000);
                    if (place_class == "CANALS" && !featureAttribute(tags, "CEMT"))
                        max_scale = stricter_scale_limit(max_scale, 30000);
                    if (place_class == "SEAARE" && tag("natural") == "water" && tag("water").empty())
                        max_scale = stricter_scale_limit(max_scale, 45000);
                }
                spaceName = true;
            }
            if (catalogue_text && spaceName && !place_name.empty()) {
                const float source = stricter_scale_limit(feature_scale_limit(feature), max_scale);
                if (source > 0) {
                    geometry_bounds_.include(position);
                    waterwayNames_.add(place_name, std::move(point), source);
                    return;
                }
            }
        }
        if (max_scale > 0 && !unbounded_base) {
            point.attributes.emplace_back("PORTRAYAL_RULE_SCALE", std::to_string(max_scale));
        }
        if (display_base && !community_) point.attributes.emplace_back("PORTRAYAL_DISPLAY_BASE", "1");
        if (unbounded_base) point.attributes.emplace_back("PORTRAYAL_UNBOUNDED_BASE", "1");
        const auto scamin = unbounded_base ? 0.F : stricter_scale_limit(feature_scale_limit(feature), max_scale);
        if (scamin > 0) {
            point.attributes.emplace_back("SCAMIN", std::to_string(scamin));
        }
        geometry_bounds_.include(position);
        emitPoint(std::move(point));
    }

    void catalogue_marks(XY center, const OGRFeature& feature, const Style& style, std::string_view acronym) {
        for (const auto& mark : style.catalogue_symbols) {
            const auto offset_x = mark.offset_x * metres_per_mm_;
            const auto offset_y = mark.offset_y * metres_per_mm_;
            const auto angle = std::fmod(std::fmod(mark.rotation, 360.0) + 360.0, 360.0);
            add_chart_instruction({center.x + offset_x, center.y + offset_y}, feature,
                "SY(" + std::string(mark.glyph) + ',' + std::to_string(angle) + ')', false, mark.max_scale,
                {}, acronym, mark.depth_unit, mark.display_base, mark.unbounded_base);
        }
        std::string text_block;
        float text_scale{};
        SoundingUnit text_unit{SoundingUnit::any};
        for (const auto& text : style.catalogue_text) {
            const auto instruction = catalogue_text_instruction(text);
            if (instruction.empty()) continue;
            if (!text_block.empty() && (text.max_scale != text_scale || text.depth_unit != text_unit)) {
                add_chart_instruction(center, feature, std::move(text_block), true, text_scale, {}, acronym, text_unit);
                text_block.clear();
            }
            if (!text_block.empty()) text_block += ';';
            text_block += instruction;
            text_scale = text.max_scale;
            text_unit = text.depth_unit;
        }
        if (!text_block.empty()) {
            add_chart_instruction(center, feature, std::move(text_block), true, text_scale, {}, acronym, text_unit);
        }
    }

    void line(const OGRLineString& source, const Style& style) {
        const auto* approximate = style.approximate_boundary;
        if (!approximate || source.getNumPoints() < 2) {
            line_run(source, style);
            return;
        }
        OGRLineString run;
        run.addPoint(source.getX(0), source.getY(0));
        bool is_approximate = approximate->segments.contains(segment_at(source, 1));
        const auto emit_run = [&] {
            if (is_approximate) {
                for (const auto& stroke : approximate->strokes) line_stroke(run, stroke, style.max_scale);
            } else {
                line_run(run, style);
            }
        };
        for (int i = 1; i < source.getNumPoints(); ++i) {
            const bool next_approximate = approximate->segments.contains(segment_at(source, i));
            if (next_approximate != is_approximate) {
                emit_run();
                run.empty();
                run.addPoint(source.getX(i - 1), source.getY(i - 1));
                is_approximate = next_approximate;
            }
            run.addPoint(source.getX(i), source.getY(i));
        }
        emit_run();
    }

    void line_run(const OGRLineString& source, const Style& style) {
        if (!style.catalogue_strokes.empty()) {
            for (const auto& stroke : style.catalogue_strokes) {
                line_stroke(source, stroke, style.max_scale);
            }
            return;
        }
        if (patterns_ && !style.complex_line.empty()) {
            const auto definition = patterns_->parsed().lines.find(std::string(style.complex_line));
            if (definition != patterns_->parsed().lines.end()) {
                for (const auto& stroke : definition->second) {
                    line_stroke(source, stroke, style.max_scale);
                }
                return;
            }
        }
        if (patterns_ && style.dashed) {
            // S-101 PortrayalModel.lua SimpleLineStyle('dash') uses a 3.6 mm
            // segment in each 5.4 mm repeat interval.
            line_stroke(source, {.color = "CHGRD", .width = style.width_mm, .interval = 5.4,
                                 .dashes = {{0, 3.6}}, .symbols = {}}, style.max_scale, style.edge);
            return;
        }
        if (patterns_ && style.width_mm > 0.32 && style.edge) {
            for (int index = 1; index < source.getNumPoints(); ++index) {
                stroke_segment(project(source, index - 1), project(source, index), style.edge,
                               style.width_mm * line_metres_per_mm_, style.max_scale);
            }
            return;
        }
        if (!style.edge || source.getNumPoints() < 2) {
            return;
        }
        auto& output = (deferredPaint_ ? deferredLines_ : lines_)[static_cast<std::size_t>(style.pass)];
        XY previous = project(source, 0);
        for (int i = 1; i < source.getNumPoints(); ++i) {
            const auto current = project(source, i);
            if (finite(previous) && finite(current) &&
                (current.x != previous.x || current.y != previous.y)) {
                const auto limit = style.banks
                    ? stricter_scale_limit(style.max_scale, style.banks->limit(previous, current))
                    : style.max_scale;
                output.push_back(vertex(previous, style.edge, limit));
                output.push_back(vertex(current, style.edge, limit));
                geometry_bounds_.include(previous);
                geometry_bounds_.include(current);
            }
            previous = current;
        }
    }

    void motif(XY location, const std::string& glyph, float max_scale, double metres_per_mm, double rotation = 0,
               std::optional<ChartBounds> clip = std::nullopt, SymbolClipTriangle triangle = {}) {
        EncPoint point{static_cast<float>(location.x), static_cast<float>(location.y), "NEWOBJ", {},
                       EncMotif{.glyph = glyph,
                                .metres_per_mm = static_cast<float>(metres_per_mm),
                                .rotation_degrees = static_cast<float>(rotation),
                                .clip = clip,
                                .clip_triangle = triangle,
                                .max_scale = max_scale}};
        point.source_record = source_record_;
        emitPoint(std::move(point));
        if (!clip) {
            geometry_bounds_.include(location);
        }
    }

    void stroke_segment(XY start, XY end, Color color, double width, float max_scale) {
        const XY delta{end.x - start.x, end.y - start.y};
        const auto length = std::hypot(delta.x, delta.y);
        if (!std::isfinite(length) || length <= 0 || width <= 0 || !color) {
            return;
        }
        const XY normal{-delta.y * width / (2 * length), delta.x * width / (2 * length)};
        const XY a{start.x + normal.x, start.y + normal.y};
        const XY b{start.x - normal.x, start.y - normal.y};
        const XY c{end.x + normal.x, end.y + normal.y};
        const XY d{end.x - normal.x, end.y - normal.y};
        for (const auto point : {a, b, c, b, c, d}) {
            auto rendered = vertex(point, color, max_scale);
            rendered.layer = ChartLayer::contours;
            (deferredPaint_ ? deferredStrokes_ : strokes_).push_back(rendered);
        }
        geometry_bounds_.include(start);
        geometry_bounds_.include(end);
    }

    void line_stroke(const OGRLineString& source, const Chart1Stroke& stroke, float feature_limit,
                     Color override_color = 0) {
        const auto interval = stroke.interval * line_metres_per_mm_;
        const auto color = override_color ? override_color : chart_one_color(stroke.color, patterns_);
        const auto max_scale = stricter_scale_limit(feature_limit, stroke.max_scale);
        double accumulated = 0;
        std::size_t repeats = 0;
        for (int index = 1; index < source.getNumPoints(); ++index) {
            const auto start = project(source, index - 1);
            const auto end = project(source, index);
            const XY delta{end.x - start.x, end.y - start.y};
            const auto length = std::hypot(delta.x, delta.y);
            if (!std::isfinite(length) || length == 0) {
                continue;
            }
            const XY along{delta.x / length, delta.y / length};
            const auto offset = stroke.offset * line_metres_per_mm_;
            const auto point_at = [&](double distance) {
                return XY{start.x + distance * along.x - offset * along.y,
                          start.y + distance * along.y + offset * along.x};
            };
            const auto pen_width = stroke.width * line_metres_per_mm_;
            if (interval <= 0) {
                stroke_segment(point_at(0), point_at(length), color, pen_width, max_scale);
            } else {
                const auto end_distance = accumulated + length;
                const auto rotation = std::atan2(-along.y, along.x) / degree;
                for (auto repeat = std::floor(accumulated / interval) * interval - interval;
                     repeat < end_distance; repeat += interval) {
                    if (++repeats > chart1_repeat_limit) {
                        throw std::runtime_error("Chart 1 line exceeds the pattern repetition limit");
                    }
                    for (const auto& dash : stroke.dashes) {
                        const auto begin = repeat + dash.start * line_metres_per_mm_;
                        const auto finish = begin + dash.length * line_metres_per_mm_;
                        const auto visible_start = std::max(begin, accumulated);
                        const auto visible_end = std::min(finish, end_distance);
                        if (visible_start < visible_end) {
                            stroke_segment(point_at(visible_start - accumulated),
                                           point_at(visible_end - accumulated), color, pen_width, max_scale);
                        }
                    }
                    for (const auto& glyph : stroke.symbols) {
                        const auto glyph_position = repeat + glyph.position * line_metres_per_mm_;
                        if (!glyph.glyph.empty() && glyph_position >= accumulated && glyph_position < end_distance) {
                            motif(point_at(glyph_position - accumulated), glyph.glyph, max_scale,
                                  line_metres_per_mm_, rotation);
                        }
                    }
                }
            }
            accumulated += length;
        }
    }

    void hazard_line(const OGRLineString& source, std::string_view acronym,
                     const OGRFeature& feature) {
        OGRLineString projected;
        for (int i = 0; i < source.getNumPoints(); ++i) {
            const auto position = project(source, i);
            if (!finite(position)) {
                return;
            }
            projected.addPoint(position.x, position.y);
        }
        if (projected.getNumPoints() < 2) {
            return;
        }
        const auto ctx = geos_.context;
        GeosGeometry shape(projected.exportToGEOS(ctx), GeosDeleter{ctx});
        if (shape) {
            GeosGeometry location(GEOSInterpolateNormalized_r(ctx, shape.get(), 0.5), GeosDeleter{ctx});
            place_symbol(std::move(shape), location, acronym, feature);
        }
    }

    void polygon(const OGRPolygon& source, std::string_view acronym, const OGRFeature& feature,
                 const Style& style) {
        const auto component = polygonComponent_++;
        const auto* exterior = source.getExteriorRing();
        if (!exterior) {
            return;
        }

        if (style.edge || !style.catalogue_strokes.empty() || !style.complex_line.empty()) {
            if (acronym != "M_NSYS" || !coincides_with_coverage(*exterior)) {
                line(*exterior, style);
            }
            for (int i = 0; i < source.getNumInteriorRings(); ++i) {
                line(*source.getInteriorRing(i), style);
            }
        }

        if (!style.fill && !style.surface_symbol && style.pattern_fill.empty() &&
            style.catalogue_fills.empty() && style.catalogue_symbols.empty() && style.catalogue_text.empty() &&
            !style.place_name) {
            return;
        }
        // Keep tiny areas on the fast in-process triangulation path. Cached
        // fills contain positions only. Colors, scale and source ordinals are
        // assigned after running the current catalogue rules.
        const auto* digest = areaGeometry_ && !deferredPaint_ && style.fill &&
                             source.WkbSize() >= (max_area_part_coordinates * 2 * sizeof(double))
            ? &areaGeometryDigest() : nullptr;
        const auto maxScale = stricter_scale_limit(style.max_scale, style.fill_max_scale);
        const auto replayed = digest && areaGeometry_->replay(*digest, origin_, component,
            [&](std::span<const AreaGeometryCache::Position> points) {
                auto& output = areaOutput(style);
                for (const auto& [x, y] : points) {
                    output.push_back(vertex({x, y}, style.fill, maxScale));
                    geometry_bounds_.include({x, y});
                }
            });
        if (replayed && !style.surface_symbol && style.pattern_fill.empty() && style.catalogue_fills.empty() &&
            style.catalogue_symbols.empty() && style.catalogue_text.empty() && !style.place_name) return;
        if (auto projected = projectPolygon(source)) {
            fill_and_symbol(*projected, acronym, feature, style, digest, component, replayed);
        } else if (!replayed) {
            rejected_polygons_ += style.fill != 0;
        }
    }

    std::optional<OGRPolygon> projectPolygon(const OGRPolygon& source) const {
        OGRPolygon projected;
        const auto* exterior = source.getExteriorRing();
        if (!exterior || !add_projected_ring(projected, *exterior)) return {};
        for (int i = 0; i < source.getNumInteriorRings(); ++i) {
            if (!add_projected_ring(projected, *source.getInteriorRing(i))) return {};
        }
        return projected;
    }

    bool coincides_with_coverage(const OGRLinearRing& ring) const {
        if (coverage_.empty()) {
            return false;
        }
        Bounds exterior;
        for (int index = 0; index < ring.getNumPoints(); ++index) {
            const auto point = project(ring, index);
            if (finite(point)) {
                exterior.include(point);
            }
        }
        const auto a = exterior.frame();
        const auto b = coverage_.frame();
        constexpr double tolerance = 0.5;
        return std::abs(a.min_x - b.min_x) <= tolerance && std::abs(a.min_y - b.min_y) <= tolerance &&
               std::abs(a.max_x - b.max_x) <= tolerance && std::abs(a.max_y - b.max_y) <= tolerance;
    }

    bool add_projected_ring(OGRPolygon& polygon, const OGRLinearRing& source, bool match_vertices = false) const {
        const auto sourceCount = source.getNumPoints();
        auto ring = std::make_unique<OGRLinearRing>();
        ring->setNumPoints(sourceCount, false);
        if (ring->getNumPoints() != sourceCount) return false;
        int count = 0;
        XY previous{};
        for (int i = 0; i < sourceCount; ++i) {
            auto position = project(source, i);
            if (!finite(position)) {
                return false;
            }
            if (match_vertices) {
                position = {static_cast<float>(position.x), static_cast<float>(position.y)};
            }
            if (count == 0 || position.x != previous.x || position.y != previous.y) {
                ring->setPoint(count++, position.x, position.y);
                previous = position;
            }
        }
        if (count != sourceCount) ring->setNumPoints(count, false);
        ring->closeRings();
        if (ring->getNumPoints() < 4) {
            return false;
        }
        return polygon.addRingDirectly(ring.release()) == OGRERR_NONE;
    }

    const AreaGeometryCache::Digest& areaGeometryDigest() {
        if (!areaDigest_) areaDigest_ = AreaGeometryCache::digest(current_feature_->geometry);
        return *areaDigest_;
    }

    VertexBatch& areaOutput(const Style& style) {
        return (deferredPaint_ ? deferredTriangles_ : triangles_)[static_cast<std::size_t>(style.pass)];
    }

    void fill_and_symbol(const OGRPolygon& polygon, std::string_view acronym,
                         const OGRFeature& feature, const Style& style, const AreaGeometryCache::Digest* digest,
                         std::size_t component, bool replayed) {
        const auto ctx = geos_.context;
        GeosGeometry shape(polygon.exportToGEOS(ctx), GeosDeleter{ctx});
        if (!shape) {
            rejected_polygons_ += style.fill != 0;
            return;
        }

        if (patterns_) {
            const auto paint_pattern = [&](std::string_view name, float rule_limit) {
                if (const auto pattern = patterns_->parsed().fills.find(std::string(name)); pattern != patterns_->parsed().fills.end()) {
                    patterned_fill(polygon, pattern->second, stricter_scale_limit(style.max_scale, rule_limit));
                }
            };
            if (!style.pattern_fill.empty()) {
                paint_pattern(style.pattern_fill, 0);
            }
            for (const auto& pattern : style.catalogue_fills) {
                paint_pattern(pattern.name, pattern.max_scale);
            }
        }

        if (style.fill && !replayed) {
            auto& output = areaOutput(style);
            const auto start = output.size();
            const auto max_scale = stricter_scale_limit(style.max_scale, style.fill_max_scale);
            if (!append_area_triangles(shape.get(), style.fill, max_scale, output, digest, component)) {
                GeosGeometry triangulation(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()),
                                           GeosDeleter{ctx});
                if (!triangulation) {
                    GeosGeometry repaired(GEOSMakeValid_r(ctx, shape.get()), GeosDeleter{ctx});
                    if (repaired) {
                        shape = std::move(repaired);
                        triangulation.reset(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()));
                    }
                }
                if (triangulation) append_triangles(triangulation.get(), style.fill, max_scale, output);
            }
            rejected_polygons_ += output.size() == start;
        }

        GeosGeometry location(nullptr, GeosDeleter{ctx});
        const bool catalogue_marks_present = !style.catalogue_symbols.empty() || !style.catalogue_text.empty();
        if (catalogue_marks_present || style.place_name || style.surface_symbol) {
            location.reset(GEOSPointOnSurface_r(ctx, shape.get()));
            XY position{};
            if ((catalogue_marks_present || style.place_name) && location &&
                GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
                GEOSGeomGetY_r(ctx, location.get(), &position.y) && finite(position)) {
                double area = 0;
                if (style.place_name && GEOSArea_r(ctx, shape.get(), &area) &&
                    style.place_name->consider(position, area) && acronym == "FAIRWY") {
                    fairway_area_labels(polygon, shape.get(), *style.place_name);
                }
                catalogue_marks(position, feature, style, acronym);
            }
        }
        if (style.surface_symbol) {
            place_symbol(std::move(shape), location, acronym, feature);
        } else if (acronym == "DEPARE") {
            if (const auto minimum = number(feature, "DRVAL1")) {
                surrounding_depths_.area(std::move(shape), *minimum);
            }
        }
    }

    // Try the exact directed-edge certificate before recursively clipping a
    // medium shoreline. Keep the smaller bound for the GEOS fallback.
    static constexpr int min_certified_coordinates = 4;
    static constexpr int max_certified_coordinates = 4096;
    static constexpr int max_area_part_coordinates = 512;

    bool append_area_triangles(const GEOSGeometry* area, Color color, float max_scale, VertexBatch& output,
                               const AreaGeometryCache::Digest* digest, std::size_t component) {
        const auto ctx = geos_.context;
        const auto count = GEOSGetNumCoordinates_r(ctx, area);
        if (count < min_certified_coordinates || GEOSisValid_r(ctx, area) != 1) return false;
        checkPortrayalStop(stop_);
        const bool small = count <= max_area_part_coordinates;
        if (small && !digest) return append_certified_area(area, static_cast<unsigned>(count), color, max_scale, output);

        // Commit a complete area at once. Provisional batches live only
        // until this polygon is accepted. Reuse one spill file across rings.
        auto available = areaBufferBytes_;
        VertexBatch staged;
        if (!small && !area_triangle_file_.empty()) {
            staged.spillTo(area_triangle_file_, &available, &areaSpill_);
        }
        const auto previous_bounds = geometry_bounds_;
        const auto accepted = small ? append_certified_area(area, static_cast<unsigned>(count), color, max_scale, staged)
                                    : triangulate_area_part(area, color, max_scale, staged, 0);
        if (!accepted || staged.size() == 0) {
            geometry_bounds_ = previous_bounds;
            return false;
        }

        // Cache only successful triangulations of original valid areas.
        // The fallback can repair and replace the shape used by catalogue marks.
        std::size_t chunk{};
        staged.replay([&](std::span<const ChartVertex> vertices) {
            if (digest) areaGeometry_->append(*digest, origin_, component, chunk++, vertices);
            output.append(vertices);
        }, stop_);
        if (digest) areaGeometry_->complete(*digest, origin_, component, chunk);
        return true;
    }

    GeosGeometry clip_area(const GEOSGeometry* area, const chart::Bounds& bounds) const {
        const auto ctx = geos_.context;
        GeosGeometry clipped(GEOSClipByRect_r(ctx, area, bounds.west, bounds.south, bounds.east, bounds.north),
                             GeosDeleter{ctx});
        if (clipped && GEOSisValid_r(ctx, clipped.get()) == 1) return clipped;
        // Fast rectangle clipping may return invalid rings where it meets
        // holes or shared vertices. Use a full intersection for those cuts.
        GeosGeometry rectangle(GEOSGeom_createRectangle_r(ctx, bounds.west, bounds.south, bounds.east, bounds.north),
                               GeosDeleter{ctx});
        clipped.reset(rectangle ? GEOSIntersection_r(ctx, area, rectangle.get()) : nullptr);
        if (clipped && GEOSisValid_r(ctx, clipped.get()) != 1) clipped.reset();
        return clipped;
    }

    bool append_certified_area(const GEOSGeometry* area, unsigned coordinate_count, Color color,
                               float max_scale, VertexBatch& output) {
        const auto ctx = geos_.context;
        using Coordinate = std::array<double, 2>;
        using Ring = std::vector<Coordinate>;
        using Index = std::uint32_t;
        std::vector<Ring> rings;
        std::vector<Coordinate> vertices;
        std::vector<std::uint32_t> edges;
        vertices.reserve(coordinate_count);
        edges.reserve(coordinate_count * 5);
        const auto edge = [&](Index from, Index to) {
            const auto lo = std::min(from, to);
            const auto hi = std::max(from, to);
            edges.push_back((lo * coordinate_count + hi) * 2 + (from < to));
        };
        const auto append_ring = [&](const GEOSGeometry* ring, bool exterior) {
            const auto* seq = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
            unsigned size{};
            char ccw{};
            if (!seq || !GEOSCoordSeq_getSize_r(ctx, seq, &size) || size < 4 ||
                !GEOSCoordSeq_isCCW_r(ctx, seq, &ccw)) return false;
            const auto start = static_cast<Index>(vertices.size());
            auto& points = rings.emplace_back(size - 1);
            for (Index i = 0; i < points.size(); ++i) {
                auto& [x, y] = points[i];
                if (!GEOSCoordSeq_getXY_r(ctx, seq, i, &x, &y) || !std::isfinite(x) || !std::isfinite(y)) return false;
                vertices.push_back(points[i]);
                const auto current = start + i;
                const auto next = start + (i + 1) % static_cast<Index>(points.size());
                if ((ccw != 0) == exterior) edge(next, current);
                else edge(current, next);
            }
            return true;
        };
        if (!append_ring(GEOSGetExteriorRing_r(ctx, area), true)) return false;
        const auto holes = GEOSGetNumInteriorRings_r(ctx, area);
        if (holes < 0) return false;
        for (int i = 0; i < holes; ++i) {
            if (!append_ring(GEOSGetInteriorRingN_r(ctx, area, i), false)) return false;
        }
        auto indices = mapbox::earcut<Index>(rings);
        if (indices.empty() || indices.size() % 3 != 0 ||
            indices.size() > 3 * (vertices.size() + 2 * static_cast<unsigned>(holes) - 2)) return false;
        for (std::size_t i = 0; i < indices.size(); i += 3) {
            auto& a = indices[i];
            auto& b = indices[i + 1];
            auto& c = indices[i + 2];
            if (std::max({a, b, c}) >= vertices.size()) return false;
            const auto orient = GEOSOrientationIndex_r(ctx, vertices[a][0], vertices[a][1], vertices[b][0], vertices[b][1],
                                                       vertices[c][0], vertices[c][1]);
            if (orient == -1) std::swap(b, c);
            else if (orient != 1) return false;
            edge(a, b);
            edge(b, c);
            edge(c, a);
        }
        // Positive triangles cover the same region as the source exactly if
        // their directed interior edges cancel and only its rings remain.
        std::ranges::sort(edges);
        for (std::size_t i = 0; i < edges.size();) {
            const auto key = edges[i] / 2;
            int winding = 0;
            do {
                winding += (edges[i++] & 1) ? 1 : -1;
            } while (i < edges.size() && edges[i] / 2 == key);
            if (winding) return false;
        }
        // No provisional vertex array is needed after all edges cancel.
        for (const auto index : indices) {
            const auto& [x, y] = vertices[index];
            const XY position{x, y};
            output.push_back(vertex(position, color, max_scale));
            geometry_bounds_.include(position);
        }
        return true;
    }

    bool triangulate_area_part(const GEOSGeometry* area, Color color, float max_scale,
                               VertexBatch& output, unsigned level) {
        checkPortrayalStop(stop_);
        const auto ctx = geos_.context;
        const auto type = GEOSGeomTypeId_r(ctx, area);
        if (type == GEOS_GEOMETRYCOLLECTION || type == GEOS_MULTIPOLYGON) {
            const auto count = GEOSGetNumGeometries_r(ctx, area);
            if (count < 0) return false;
            // A clip can yield many disjoint polygons. Unpacking that result
            // is not another spatial cut. Charging both exhausted the split
            // budget early and retriangulated the entire parent in memory.
            for (int index = 0; index < count; ++index) {
                const auto* part = GEOSGetGeometryN_r(ctx, area, index);
                if (!part || !triangulate_area_part(part, color, max_scale, output, level)) return false;
            }
            return true;
        }
        if (type < 0) return false;
        // The intersection of a block edge and an adjacent polygon can be a
        // line or point. It has no area to fill.
        if (type != GEOS_POLYGON || GEOSisEmpty_r(ctx, area) == 1) return true;
        const auto count = GEOSGetNumCoordinates_r(ctx, area);
        if (count < 0) return false;
        if (count >= min_certified_coordinates && count <= max_certified_coordinates &&
            append_certified_area(area, static_cast<unsigned>(count), color, max_scale, output)) {
            return true;
        }
        if (count <= max_area_part_coordinates) {
            const GeosGeometry triangles(GEOSConstrainedDelaunayTriangulation_r(ctx, area), GeosDeleter{ctx});
            if (!triangles) return false;
            const auto start = output.size();
            append_triangles(triangles.get(), color, max_scale, output);
            return output.size() != start;
        }

        chart::Bounds bounds;
        if (level >= 20 || !GEOSGeom_getExtent_r(ctx, area, &bounds.west, &bounds.south, &bounds.east, &bounds.north)) {
            return false;
        }
        auto first = bounds;
        auto second = bounds;
        if (bounds.east - bounds.west >= bounds.north - bounds.south) {
            const auto mid = std::midpoint(bounds.west, bounds.east);
            if (!(mid > bounds.west && mid < bounds.east)) return false;
            first.east = second.west = mid;
        } else {
            const auto mid = std::midpoint(bounds.south, bounds.north);
            if (!(mid > bounds.south && mid < bounds.north)) return false;
            first.north = second.south = mid;
        }
        // Output is provisional until the whole area passes. Keep just one
        // child alive per cut, even for very large shoreline polygons.
        double total{}, left{}, right{};
        if (!GEOSArea_r(ctx, area, &total) || !(total > 0)) return false;
        {
            const auto lower = clip_area(area, first);
            if (!lower || !GEOSArea_r(ctx, lower.get(), &left) ||
                !triangulate_area_part(lower.get(), color, max_scale, output, level + 1)) return false;
        }
        const auto upper = clip_area(area, second);
        if (!upper || !GEOSArea_r(ctx, upper.get(), &right) ||
            std::abs((left + right) - total) > total * 1e-8) return false;
        return triangulate_area_part(upper.get(), color, max_scale, output, level + 1);
    }

    void fairway_area_labels(const OGRPolygon& polygon, const GEOSGeometry* shape, PlaceName& name) const {
        OGREnvelope bounds;
        polygon.getEnvelope(&bounds);
        const double width = bounds.MaxX - bounds.MinX;
        const double height = bounds.MaxY - bounds.MinY;
        const bool horizontal = width >= height;
        const double span = std::max(width, height);
        const auto spacing = fairway_label_spacing_mm * metres_per_mm_;
        const auto sections = fairway_sections(span, spacing);
        if (sections < 2) return;

        // Take an interior point in each strip so a partial view can still show the channel name.
        const auto ctx = geos_.context;
        for (int section = 0; section < sections; ++section) {
            const auto start = span * section / sections;
            const auto end = span * (section + 1) / sections;
            GeosGeometry clipped(GEOSClipByRect_r(ctx, shape,
                bounds.MinX + (horizontal ? start : 0), bounds.MinY + (horizontal ? 0 : start),
                horizontal ? bounds.MinX + end : bounds.MaxX, horizontal ? bounds.MaxY : bounds.MinY + end),
                GeosDeleter{ctx});
            if (!clipped) continue;
            const GeosGeometry location(GEOSPointOnSurface_r(ctx, clipped.get()), GeosDeleter{ctx});
            XY position{};
            if (location && GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
                GEOSGeomGetY_r(ctx, location.get(), &position.y) && GEOSContains_r(ctx, shape, location.get()) == 1) {
                name.repeat(position, spacing);
            }
        }
    }

    void patterned_fill(const OGRPolygon& polygon, const Chart1Fill& pattern, float max_scale) {
        if (!patterns_->symbol_atlas) {
            return;
        }
        const auto& symbols = patterns_->symbol_atlas->symbols;
        const auto sprite = symbols.find(pattern.glyph);
        if (sprite == symbols.end()) {
            return;
        }
        OGREnvelope envelope;
        polygon.getEnvelope(&envelope);
        const auto* ring = polygon.getExteriorRing();
        if (!ring) {
            return;
        }
        bool rectangle = ring->getNumPoints() == 5 && polygon.getNumInteriorRings() == 0;
        for (int index = 0; rectangle && index < 4; ++index) {
            // All four edges must follow the axes and use the full envelope.
            const auto x = ring->getX(index);
            const auto y = ring->getY(index);
            rectangle = (x == envelope.MinX || x == envelope.MaxX) &&
                        (y == envelope.MinY || y == envelope.MaxY) &&
                        ((x == ring->getX(index + 1)) != (y == ring->getY(index + 1)));
        }
        const ChartBounds clip{static_cast<float>(envelope.MinX), static_cast<float>(envelope.MinY),
                               static_cast<float>(envelope.MaxX), static_cast<float>(envelope.MaxY)};
        geometry_bounds_.include({envelope.MinX, envelope.MinY});
        geometry_bounds_.include({envelope.MaxX, envelope.MaxY});
        const auto step_x = pattern.repeat_x * metres_per_mm_;
        const auto step_y = pattern.repeat_y * metres_per_mm_;
        const auto stagger_x = pattern.stagger_x * metres_per_mm_;
        const auto ctx = geos_.context;
        GeosGeometry shape(rectangle ? nullptr : polygon.exportToGEOS(ctx), GeosDeleter{ctx});
        if (shape && GEOSisValid_r(ctx, shape.get()) != 1) {
            shape.reset(GEOSMakeValid_r(ctx, shape.get()));
        }
        const auto release = [ctx](const GEOSPreparedGeometry* prepared) {
            GEOSPreparedGeom_destroy_r(ctx, prepared);
        };
        const std::unique_ptr<const GEOSPreparedGeometry, decltype(release)> prepared(
            shape ? GEOSPrepare_r(ctx, shape.get()) : nullptr, release);
        const auto scale = static_cast<float>(metres_per_mm_) / portrayal_pixels_per_mm;
        const auto& glyph = sprite->second;
        const double width = glyph.width * scale;
        const double height = glyph.height * scale;
        const auto emit_tile = [&](XY center) {
            if (rectangle) {
                motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip);
                return;
            }
            const double left = static_cast<float>(center.x) - static_cast<double>(glyph.anchor_x) * scale;
            const double top = static_cast<float>(center.y) + static_cast<double>(glyph.anchor_y) * scale;
            const GeosGeometry tile(GEOSGeom_createRectangle_r(ctx, left, top - height, left + width, top),
                                    GeosDeleter{ctx});
            if (!prepared || !tile) {
                return;
            }
            if (GEOSPreparedCovers_r(ctx, prepared.get(), tile.get()) == 1) {
                motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip);
                return;
            }
            if (GEOSPreparedIntersects_r(ctx, prepared.get(), tile.get()) != 1) {
                return;
            }
            const GeosGeometry clipped(GEOSIntersection_r(ctx, shape.get(), tile.get()), GeosDeleter{ctx});
            const GeosGeometry mesh(clipped ? GEOSConstrainedDelaunayTriangulation_r(ctx, clipped.get()) : nullptr,
                                    GeosDeleter{ctx});
            if (mesh) {
                const auto quantize = [](double fraction) {
                    return static_cast<std::uint16_t>(std::lround(std::clamp(fraction, 0.0, 1.0) *
                                                                 symbol_clip_extent));
                };
                for_each_triangle(mesh.get(), [&](const std::array<XY, 3>& vertices) {
                    SymbolClipTriangle triangle{};
                    for (std::size_t i = 0; i < vertices.size(); ++i) {
                        triangle[2 * i] = quantize((vertices[i].x - left) / width);
                        triangle[2 * i + 1] = quantize((top - vertices[i].y) / height);
                    }
                    if (triangle != SymbolClipTriangle{}) {
                        motif(center, pattern.glyph, max_scale, metres_per_mm_, 0, clip, triangle);
                    }
                });
            }
        };
        if (stagger_x != 0) {
            // Center a tile on each narrow sample to display its complete glyph,
            // and preserve the catalogue lattice's stagger in adjacent rows.
            const XY centre{(envelope.MinX + envelope.MaxX) / 2, (envelope.MinY + envelope.MaxY) / 2};
            const auto columns = std::ceil((envelope.MaxX - envelope.MinX) / (2 * step_x)) + 1;
            const auto rows = std::ceil((envelope.MaxY - envelope.MinY) / (2 * step_y)) + 1;
            if ((2 * columns + 1) * (2 * rows + 1) > chart1_repeat_limit) {
                throw std::runtime_error("Chart 1 area exceeds the pattern repetition limit");
            }
            for (auto row = -static_cast<int>(rows); row <= static_cast<int>(rows); ++row) {
                const auto row_x = std::remainder(row * stagger_x, step_x);
                for (auto column = -static_cast<int>(columns); column <= static_cast<int>(columns); ++column) {
                    emit_tile({centre.x + column * step_x + row_x, centre.y + row * step_y});
                }
            }
            return;
        }
        const auto columns = std::ceil((envelope.MaxX - envelope.MinX) / step_x) + 1;
        const auto rows = std::ceil((envelope.MaxY - envelope.MinY) / step_y) + 1;
        if (columns * rows > chart1_repeat_limit) {
            throw std::runtime_error("Chart 1 area exceeds the pattern repetition limit");
        }
        for (std::size_t row = 0; row < static_cast<std::size_t>(rows); ++row) {
            for (std::size_t column = 0; column < static_cast<std::size_t>(columns); ++column) {
                emit_tile({envelope.MinX + column * step_x, envelope.MinY + row * step_y});
            }
        }
    }

    void place_symbol(GeosGeometry shape, const GeosGeometry& location,
                      std::string_view acronym, const OGRFeature& feature) {
        const auto ctx = geos_.context;
        XY position{};
        if (location && GEOSGeomGetX_r(ctx, location.get(), &position.x) &&
            GEOSGeomGetY_r(ctx, location.get(), &position.y) && finite(position)) {
            if (!underwater_hazard(acronym)) shape.reset();
            symbol(position, acronym, feature, std::move(shape));
        }
    }

    void for_each_triangle(const GEOSGeometry* triangulation, const auto& emit) {
        const auto ctx = geos_.context;
        const auto type = GEOSGeomTypeId_r(ctx, triangulation);
        if (type == GEOS_POLYGON) {
            const auto* ring = GEOSGetExteriorRing_r(ctx, triangulation);
            const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(ctx, ring) : nullptr;
            unsigned int size{};
            if (!coordinates || !GEOSCoordSeq_getSize_r(ctx, coordinates, &size) || size != 4) {
                return;
            }
            std::array<XY, 3> positions{};
            for (unsigned int i = 0; i < positions.size(); ++i) {
                if (!GEOSCoordSeq_getXY_r(ctx, coordinates, i, &positions[i].x, &positions[i].y) ||
                    !finite(positions[i])) {
                    return;
                }
            }
            emit(positions);
        } else if (type == GEOS_GEOMETRYCOLLECTION || type == GEOS_MULTIPOLYGON) {
            for (int i = 0, count = GEOSGetNumGeometries_r(ctx, triangulation); i < count; ++i) {
                for_each_triangle(GEOSGetGeometryN_r(ctx, triangulation, i), emit);
            }
        }
    }

    void append_triangles(const GEOSGeometry* triangulation, Color color, float max_scale,
                          VertexBatch& output) {
        for_each_triangle(triangulation, [&](const std::array<XY, 3>& positions) {
            for (const auto position : positions) {
                output.push_back(vertex(position, color, max_scale));
                geometry_bounds_.include(position);
            }
        });
    }

    ChartVertex vertex(XY point, Color color, float max_scale) const {
        return {.x = static_cast<float>(point.x), .y = static_cast<float>(point.y),
                .color = color, .max_scale = max_scale, .source_record = source_record_};
    }

    Projection projection_;
    const ChartFeature* current_feature_{};
    bool community_{};
    OseaWaterwayNames waterwayNames_;
    std::uint32_t source_record_{};
    EncStandard current_standard_{EncStandard::s57};
    std::vector<std::pair<int, std::unique_ptr<OGRGeometry>>> buoyage_systems_;
    Geos geos_;
    SurroundingDepths surrounding_depths_;
    Bounds coverage_;
    Bounds geometry_bounds_;
    Batches triangles_;
    Batches lines_;
    Batches deferredTriangles_;
    Batches deferredLines_;
    VertexBatch strokes_;
    VertexBatch deferredStrokes_;
    EncScene scene_;
    EncCellLayout* layout_;
    const Chart1Patterns* patterns_;
    double metres_per_mm_;
    double line_metres_per_mm_;
    const PortrayalSettings& settings_;
    double safety_contour_;
    const ApproximateEdges& approximate_edges_;
    const NodeQualities& node_qualities_;
    const EncSceneConsumer* consumer_;
    std::size_t remainingBatchBytes_{};
    const EncTopology* topology_;
    std::stop_token stop_;
    AreaGeometryCache* areaGeometry_{};
    EncOrigin origin_{};
    std::optional<AreaGeometryCache::Digest> areaDigest_;
    std::size_t polygonComponent_{};
    std::filesystem::path area_triangle_file_;
    std::optional<StagedFile> areaSpill_;
    std::size_t areaBufferBytes_{};
    bool bufferPoints_{};
    bool deferredPaint_{};
    std::unordered_set<std::string> unsupported_geometry_rules_;
    std::unordered_set<std::string> fallback_classes_;
    std::vector<DeferredHazard> deferred_hazards_;
    std::size_t catalogue_geometries_{};
    std::size_t fallback_geometries_{};
    std::size_t rejected_polygons_{};
};

bool drawable_layer(std::string_view name) {
    return !name.empty() && name != "DSID" && name != "IsolatedNode" && name != "ConnectedNode" &&
        name != "Edge" && name != "Face" && !name.starts_with("M_") && !name.starts_with("$");
}

class SectorLightRelationships {
public:
    explicit SectorLightRelationships(EncTopology* topology) : topology_(topology) {}

    static bool considers(std::string_view acronym) {
        // S-57 UOC §12.1 allows a LIGHTS record itself to be the master when
        // the underlying structure is unknown. Other aid structures may be
        // point, curve or surface features.
        constexpr std::array<std::string_view, 20> structures{
            "BRIDGE", "BUISGL", "CRANES", "DAYMAR", "FLODOC", "FORSTC", "FSHFAC", "HULKES",
            "LITFLT", "LITVES", "LNDMRK", "MORFAC", "OFSPLF", "PILPNT", "PONTON", "PYLONS",
            "OBSTRN", "SILTNK", "SLCONS", "WRECKS",
        };
        return acronym == "C_AGGR" || equipment(acronym) || acronym.starts_with("BOY") ||
            acronym.starts_with("BCN") || std::ranges::find(structures, acronym) != structures.end();
    }

    void observe(std::string_view acronym, const OGRFeature& feature) {
        if (!considers(acronym)) return;
        const bool collection = acronym == "C_AGGR";
        const bool light = acronym == "LIGHTS";
        const std::string_view owner = text_field(feature, "LNAM");
        if (owner.empty()) return;
        const auto referencesIndex = feature.GetFieldIndex("LNAM_REFS");
        const auto rolesIndex = feature.GetFieldIndex("FFPT_RIND");
        if (referencesIndex < 0 || rolesIndex < 0) return;
        const auto* references = feature.GetFieldAsStringList(referencesIndex);
        int count{};
        const auto* roles = feature.GetFieldAsIntegerList(rolesIndex, &count);
        if (count == 0 || CSLCount(references) != count) return;
        const auto expected = collection ? 3 : 2;
        if (!std::ranges::all_of(std::span(roles, static_cast<std::size_t>(count)),
                                 [expected](int role) { return role == expected; })) {
            return;
        }
        for (int i = 0; i < count; ++i) {
            if (*references[i] != '\0' && references[i] != owner) assign(collection, references[i], owner);
        }
        if (light) assign(false, owner, owner);
    }

    void apply(std::span<EncPoint> points, std::string_view cell) const {
        for (auto& point : points) {
            if (!equipment(point.acronym)) continue;
            const auto field = [&](std::string_view name) -> std::string_view {
                const auto it = std::ranges::find(point.attributes, name,
                                                   &std::pair<std::string, std::string>::first);
                return it == point.attributes.end() ? std::string_view{} : it->second;
            };
            const auto id = field("LNAM");
            const auto structure = owner(false, id);
            if (!structure || structure->empty()) continue;
            if (*structure != id) point.attributes.emplace_back("PORTRAYAL_ASSOCIATED_SUPPORT", *structure);
            const auto node = field("PORTRAYAL_LIGHT_NODE");
            if (node.empty()) continue;
            const auto range = owner(true, id);
            if (range && range->empty()) continue;
            auto key = std::string(cell) + '/' + *structure + '/' + std::string(node);
            if (range) key += '/' + *range;
            point.attributes.emplace_back("PORTRAYAL_SECTOR_GROUP", std::move(key));
        }
    }

private:
    static bool equipment(std::string_view acronym) {
        return acronym == "LIGHTS" || acronym == "FOGSIG" || acronym == "RADRFL" || acronym == "RETRFL" ||
               acronym == "DAYMAR";
    }

    using Associations = std::unordered_map<std::string, std::string>;

    void assign(bool range, std::string_view member, std::string_view owner) {
        if (topology_) {
            topology_->addSectorOwner(range, member, owner);
            return;
        }
        auto& associations = range ? ranges_ : structures_;
        const auto [found, inserted] = associations.try_emplace(std::string(member), owner);
        // More than one master or range is ambiguous. Retain an empty marker
        // so further references cannot resolve the conflict by read order.
        if (!inserted && found->second != owner) found->second.clear();
    }

    std::optional<std::string> owner(bool range, std::string_view member) const {
        if (topology_) return topology_->sectorOwner(range, member);
        const auto& associations = range ? ranges_ : structures_;
        const auto found = associations.find(std::string(member));
        return found == associations.end() ? std::nullopt : std::optional(found->second);
    }

    EncTopology* topology_;
    Associations structures_;
    Associations ranges_;
};

std::pair<EncOrigin, std::optional<double>> scanEncRecords(const ChartRecordSource& source,
                                                          std::optional<EncOrigin> origin,
                                                          const PortrayalSettings& settings, std::stop_token stop) {
    const auto requested = settings.safety_contour;
    std::optional<FeatureBounds> coverage, drawable;
    const auto inland24 = inlandEncProfileVersion(source.metadata) == "2.4";
    double best = std::numeric_limits<double>::infinity();
    source.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t) {
        if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        if (!origin && object.bounds) {
            const auto acronym = portrayalAcronym(object, source.metadata.standard, inland24);
            if (!coverage && acronym == "M_COVR") {
                const auto* category = featureAttribute(object.sourceAttributes, "CATCOV");
                if (!category || attributeText(*category) != "2") coverage = object.bounds;
            } else if (!drawable && drawable_layer(acronym)) {
                drawable = object.bounds;
            }
        }
        if (object.type != "DepthContour" || object.geometry.empty() || best == requested) return;
        const auto* attribute = featureAttribute(object.attributes, "valueOfDepthContour");
        if (!attribute) return;
        double depth{};
        if (const auto* real = std::get_if<double>(attribute)) depth = *real;
        else if (const auto* integer = std::get_if<std::int64_t>(attribute)) depth = *integer;
        else return;
        if (depth >= requested && depth < best && (!settings.date_range ||
            visible_on_dates(*makePortrayalRecord(object, source.metadata.standard), settings.date_range))) best = depth;
    }, [&](std::string_view, std::string_view type) {
        // Once the origin is known, only contour records can affect this pass.
        return (!origin && !coverage) || (best != requested && type == "DepthContour");
    });
    if (!origin) {
        const auto bounds = coverage ? coverage : drawable;
        if (!bounds) throw std::runtime_error("The ENC cell contains no geographic geometry");
        origin = EncOrigin{bounds->maxX - bounds->minX > 180 ? bounds->maxX : (bounds->minX + bounds->maxX) / 2,
                           (bounds->minY + bounds->maxY) / 2};
    }
    return {*origin, std::isfinite(best) ? std::optional{best} : std::nullopt};
}

EncScene readEncodedRecords(GDALDataset* input, EncCellLayout* layout, const Chart1Patterns* patterns,
                            const PortrayalSettings& settings, bool feature_info, const ChartRecordSource& records,
                            std::stop_token stop, const EncSceneConsumer* output = nullptr,
                            const std::filesystem::path& workspace = {}, AreaGeometryCache* areaGeometry = nullptr) {
    const auto standard = records.metadata.standard;
    const auto& cell_id = records.metadata.cell;
    const auto s57 = standard == EncStandard::s57;
    const auto [origin, contour] = scanEncRecords(records, layout ? layout->origin : std::nullopt, settings, stop);
    const auto safety_contour = contour.value_or(settings.safety_contour);
    const auto scale = records.metadata.compilationScale;
    const auto inland = isInlandEnc(records.metadata);
    const auto inland24 = inlandEncProfileVersion(records.metadata) == "2.4";
    const auto displayBand = inland || (!s57 && records.metadata.usageBand == 0)
        ? (scale ? chartBandForScale(scale) : 0U) : records.metadata.usageBand;
    const auto metres_per_mm = scale >= 1000 ? scale / 1000.0 : default_metres_per_mm;
    // A coarse Inland ENC compilation scale such as 1:1,000,000 would turn
    // narrow strokes into hundreds of map metres. Use the existing fallback
    // display scale as the upper bound for their stroke and pattern sizes.
    const auto line_metres_per_mm = inland && !settings.chart_one
        ? std::min(metres_per_mm, default_metres_per_mm) : metres_per_mm;
    if (layout) {
        layout->origin = origin;
        layout->data_coverage.clear();
        layout->no_data_coverage.clear();
        layout->metres_per_mm = metres_per_mm;
        layout->usage_band = displayBand;
        layout->safety = {settings.safety_depth, settings.safety_contour, contour};
    }
    if (output && output->begin) output->begin(origin, metres_per_mm, displayBand);
    if (safety_contour != settings.safety_contour) {
        std::clog << cell_id << " uses the next deeper safety contour " << safety_contour
                  << " m (requested " << settings.safety_contour << " m)\n";
    }
    if (patterns && patterns->geometry_portrayal) {
        patterns->geometry_portrayal->set_safety_contour(safety_contour);
    }
    const auto approximate_edges = input && s57 && patterns && patterns->geometry_portrayal
        ? index_approximate_edges(*input) : ApproximateEdges{};
    const auto node_qualities = input && s57 && patterns ? index_node_qualities(*input) : NodeQualities{};
    std::unique_ptr<EncTopology> topology;
    if (output && s57) topology = std::make_unique<EncTopology>(records, workspace, safety_contour, stop);
    SectorLightRelationships light_relationships(topology.get());
    std::optional<EncSceneConsumer> stream;
    if (output) {
        stream = *output;
        stream->point = [&](EncPoint point) {
            if (s57) light_relationships.apply(std::span(&point, 1), cell_id);
            output->point(std::move(point));
        };
        if (output->deferredPoint) {
            stream->deferredPoint = [&](EncPoint point) {
                if (s57) light_relationships.apply(std::span(&point, 1), cell_id);
                output->deferredPoint(std::move(point));
            };
        }
    }
    GeometryReader reader(Projection(origin.longitude, origin.latitude), layout, patterns, metres_per_mm, line_metres_per_mm,
                          settings, safety_contour, approximate_edges, node_qualities,
                          stream ? &*stream : nullptr, workspace, topology.get(), stop, areaGeometry, origin);
    if (input && s57 && input->GetLayerByName("NEWOBJ")) {
        if (auto* systems = input->GetLayerByName("M_NSYS")) {
            reader.read_buoyage_systems(*systems);
        }
    }
    const bool quality_examples = settings.chart_one && cell_id == "AA5C1HIO";
    const bool data_quality = settings.data_quality.value_or(quality_examples);
    auto* systems = input && s57 && settings.chart_one ? input->GetLayerByName("M_NSYS") : nullptr;
    if (output) {
        records.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t) {
            if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
            const auto acronym = portrayalAcronym(object, standard, inland24);
            const bool depths = acronym == "DEPARE";
            const bool lights = s57 && SectorLightRelationships::considers(acronym);
            if (!depths && !lights) return;
            const auto feature = makePortrayalRecord(object, standard, input);
            if (!visible_on_dates(*feature, settings.date_range)) return;
            if (depths) reader.indexDepthAreas(*feature);
            if (lights) light_relationships.observe(acronym, *feature);
        }, [&](std::string_view source, std::string_view type) {
            // Inland features can depend on the numeric OBJL attribute.
            if (s57) return inland || source == "DEPARE" || type == "DepthArea" ||
                            SectorLightRelationships::considers(source);
            return s101FeatureAcronym(type) == "DEPARE";
        });
        reader.completeDepthIndex();
    }
    const bool chart1Metadata = settings.chart_one &&
        (systems ? systems->GetFeatureCount() > 1 : topology && topology->buoyageAreaCount() > 1);
    PortrayalRejections rejected;
    ChartClassFilter select;
    if (output && !s57 && !feature_info && !settings.date_range) {
        // Building boundaries remain in the inspection index. The footprint
        // supplies the fill, and no separate stroke is drawn for these lines.
        select = [](std::string_view source, std::string_view type) {
            return source != "osea:boundary" || type != "Building";
        };
    }
    records.replayKind(RecordKind::feature, [&](const ChartFeature& object, std::size_t ordinal) {
        if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        if (ordinal > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("ENC dataset has too many records for portrayal");
        }
        const auto sourceRecord = static_cast<std::uint32_t>(ordinal);
        const auto acronym = portrayalAcronym(object, standard, inland24);
        if (acronym != "M_COVR" && acronym != "M_QUAL" && !drawable_layer(acronym) &&
            !(chart1Metadata && acronym == "M_NSYS")) {
            return;
        }
        const auto feature = makePortrayalRecord(object, standard, input);
        if (acronym == "M_COVR") {
            if (const auto* geometry = feature->GetGeometryRef()) {
                const auto category = number(*feature, "CATCOV").value_or(1);
                reader.include_coverage(*geometry, static_cast<int>(category));
            }
            return;
        }
        if (!visible_on_dates(*feature, settings.date_range)) {
            ++rejected.date;
            return;
        }
        if (!output && s57) light_relationships.observe(acronym, *feature);
        const auto* geometry = feature->GetGeometryRef();
        const bool paper_isogon = settings.paper_isogonics && acronym == "MAGVAR" &&
            geometry && geometry->getDimension() == 1 &&
            std::abs(number(*feature, "VALMAG").value_or(181)) <= 180;
        if (feature_info || paper_isogon) {
            reader.inspect(cell_id, acronym, *feature, paper_isogon);
        }
        if (!paper_isogon) {
            if (acronym == "M_QUAL" && !data_quality) ++rejected.category;
            else reader.read(acronym, *feature, object, standard, sourceRecord);
        }
    }, select);
    if (s57 && patterns) {
        const auto emit = [&](const OGRLineString& edge, bool dashed) {
            if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
            reader.add_safety_boundary(edge, dashed);
        };
        if (topology) topology->safetyBoundaries(emit, stop);
        else for_each_safety_boundary(*input, safety_contour, emit);
    }
    auto scene = std::move(reader).finish(stop);
    if (!output) light_relationships.apply(scene.points, cell_id);
    scene.rejected = rejected;
    scene.inland = inland;
    scene.usage_band = static_cast<std::uint8_t>(std::min(displayBand, 6U));
    scene.origin = origin;
    scene.compilation_scale = static_cast<float>(metres_per_mm * 1000.0);
    return scene;
}

} // namespace

EncScene read_enc(const std::filesystem::path& base_cell, EncCellLayout* layout,
                  const Chart1Patterns* patterns, const PortrayalSettings& settings, bool feature_info,
                  const ChartDataset* ingested, std::stop_token stop) {
    const auto standard = ingested ? ingested->metadata.standard :
        (isS101Cell(base_cell) ? EncStandard::s101 : EncStandard::s57);
    auto input = openChartDataset(base_cell, standard);
    std::optional<ChartDataset> local;
    if (!ingested) {
        local.emplace(readChartDataset(*input, base_cell, standard, stop));
        ingested = &*local;
    }
    const ChartRecordSource records{ingested->metadata, [&](const ChartRecordConsumer& visit) {
        for (const auto& feature : ingested->features) visit(feature);
    }};
    return readEncodedRecords(input.get(), layout, patterns, settings, feature_info, records, stop);
}

EncScene read_enc_streamed(const std::filesystem::path&, EncCellLayout* layout,
                           const Chart1Patterns* patterns, const PortrayalSettings& settings,
                           const ChartRecordSource& records, const std::filesystem::path& workspace,
                           const EncSceneConsumer& consumer, std::stop_token stop, AreaGeometryCache* areaGeometry) {
    if (!consumer.point || !consumer.sounding) throw std::invalid_argument("Incomplete ENC primitive consumer");
    return readEncodedRecords(nullptr, layout, patterns, settings, false, records, stop, &consumer, workspace, areaGeometry);
}

} // namespace chart
