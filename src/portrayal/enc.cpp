/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/enc.hpp"
#include "enc/feature_model_gdal.hpp"
#include "portrayal/chart1_instructions.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/chart_projection.hpp"
#include "portrayal/feature_info.hpp"
#include "portrayal/feature_names.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"
#include "portrayal/portrayal_dates.hpp"
#include "portrayal/safety_edges.hpp"

#include <gdal_priv.h>
#include <geos_c.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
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
    return (type == OFTInteger || type == OFTReal) && feature.GetFieldAsDouble(index) == s57_empty_number;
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

bool geographic_name_class(std::string_view acronym) {
    static constexpr std::string_view classes[]{
        "LNDARE", "LNDRGN", "BUAARE", "SEAARE", "RIVERS", "LAKARE", "CANALS",
        "DOCARE", "HRBARE", "FAIRWY", "ACHARE", "ACHBRT", "RESARE", "BRIDGE", "LNDMRK", "BUISGL",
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
    float max_scale{};
    float fill_max_scale{};
};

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
                                Pass pass, bool shallow_pattern, bool contour_label) {
    Style result{.pass = pass};
    Chart1Stroke pen;
    PositionedSymbol placement;
    PositionedText text;
    for (std::string_view command : commands) {
        if (command.starts_with("TextInstruction:")) {
            text.label = command.substr(16);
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
                } else if (const auto named = patterns.lines.find(std::string(name)); named != patterns.lines.end()) {
                    for (auto stroke : named->second) {
                        stroke.max_scale = placement.max_scale;
                        result.catalogue_strokes.push_back(std::move(stroke));
                    }
                }
            } else if (verb == "ScaleMinimum") {
                placement.max_scale = static_cast<float>(std::max(0.0, numeric_token(argument).value_or(0)));
                text.max_scale = placement.max_scale;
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

std::uint8_t linked_node_quality(const OGRFeature& feature, const NodeQualities& qualities) {
    if (qualities.empty()) return 0;
    int count{};
    int names_count{};
    const auto* record_ids = feature.GetFieldAsIntegerList(feature.GetFieldIndex("NAME_RCID"), &count);
    const auto* record_names = feature.GetFieldAsIntegerList(feature.GetFieldIndex("NAME_RCNM"), &names_count);
    constexpr int isolated_node_record = 110;
    if (!record_ids || !record_names || count != 1 || names_count != 1 ||
        record_names[0] != isolated_node_record) {
        return 0;
    }
    const auto found = qualities.find(record_ids[0]);
    return found == qualities.end() ? 0 : found->second;
}

std::set<SourceSegment> linked_approximate_segments(const OGRFeature& feature, const ApproximateEdges& edges) {
    std::set<SourceSegment> segments;
    if (edges.empty()) return segments;
    int count{};
    int names_count{};
    const auto* record_ids = feature.GetFieldAsIntegerList(feature.GetFieldIndex("NAME_RCID"), &count);
    const auto* record_names = feature.GetFieldAsIntegerList(feature.GetFieldIndex("NAME_RCNM"), &names_count);
    if (record_ids && record_names && count == names_count) {
        constexpr int edge_record = 130;
        for (int index = 0; index < count; ++index) {
            const auto edge = edges.find(record_ids[index]);
            if (record_names[index] == edge_record && edge != edges.end()) {
                segments.insert(edge->second.begin(), edge->second.end());
            }
        }
    }
    return segments;
}

bool underwater_hazard(std::string_view acronym) {
    return acronym == "OBSTRN" || acronym == "UWTROC" || acronym == "WRECKS";
}

class SurroundingDepths {
public:
    explicit SurroundingDepths(GEOSContextHandle_t context) : context_(context) {}

    void area(GeosGeometry shape, double minimum) {
        // A non-finite DRVAL1 cannot rank a depth band.
        if (std::isfinite(minimum)) {
            areas_.push_back({std::move(shape), minimum, Prepared(nullptr, PreparedDeleter{context_})});
        }
    }

    void hazard(GeosGeometry shape, std::size_t symbol) {
        hazards_.push_back({std::move(shape), symbol});
    }

    void apply(std::vector<EncPoint>& points) {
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
                if (!crosses(*area, hazard.shape.get(), is_point)) {
                    continue;
                }
                std::array<char, 64> decimal;
                const auto result = std::to_chars(decimal.data(), decimal.data() + decimal.size(), area->minimum);
                if (result.ec == std::errc{}) {
                    points[hazard.symbol].attributes.emplace_back("SURROUNDING_DEPTH",
                        std::string(decimal.data(), result.ptr));
                }
                break;
            }
        }
    }

private:
    struct PreparedDeleter {
        GEOSContextHandle_t context;
        void operator()(const GEOSPreparedGeometry* prepared) const {
            GEOSPreparedGeom_destroy_r(context, prepared);
        }
    };
    using Prepared = std::unique_ptr<const GEOSPreparedGeometry, PreparedDeleter>;
    struct DepthArea { GeosGeometry shape; double minimum; Prepared prepared; };
    struct Hazard { GeosGeometry shape; std::size_t symbol; };

    static void collect(void* item, void* user) {
        static_cast<std::vector<DepthArea*>*>(user)->push_back(static_cast<DepthArea*>(item));
    }

    bool crosses(DepthArea& area, const GEOSGeometry* hazard, bool is_point) const {
        if (!area.prepared) {
            area.prepared.reset(GEOSPrepare_r(context_, area.shape.get()));
        }
        if (!area.prepared) {
            return is_point ? GEOSCovers_r(context_, area.shape.get(), hazard) == 1
                            : GEOSRelatePattern_r(context_, area.shape.get(), hazard, "T********") == 1;
        }
        if (is_point) {
            return GEOSPreparedCovers_r(context_, area.prepared.get(), hazard) == 1;
        }
        // A non-point hazard must enter the area's interior. Merely touching
        // the boundary should not make it a hazard in a different depth band.
        if (GEOSPreparedIntersects_r(context_, area.prepared.get(), hazard) != 1) {
            return false;
        }
        if (GEOSPreparedContainsProperly_r(context_, area.prepared.get(), hazard) == 1) {
            return true;
        }
        return GEOSRelatePattern_r(context_, area.shape.get(), hazard, "T********") == 1;
    }

    GEOSContextHandle_t context_;
    std::vector<DepthArea> areas_;
    std::vector<Hazard> hazards_;
};

class GeometryReader {
public:
    explicit GeometryReader(Projection projection, EncCellLayout* layout,
                            const Chart1Patterns* patterns, double metres_per_mm,
                            const PortrayalSettings& settings, double safety_contour,
                            const ApproximateEdges& approximate_edges, const NodeQualities& node_qualities)
        : projection_(projection), surrounding_depths_(geos_.context), layout_(layout),
          patterns_(patterns), metres_per_mm_(metres_per_mm), settings_(settings),
          safety_contour_(safety_contour), approximate_edges_(approximate_edges),
          node_qualities_(node_qualities) {}

    void read_buoyage_systems(OGRLayer& layer) {
        layer.ResetReading();
        for (Feature feature(layer.GetNextFeature(), OGRFeature::DestroyFeature); feature;
             feature.reset(layer.GetNextFeature())) {
            const auto* geometry = feature->GetGeometryRef();
            if (geometry && !geometry->IsEmpty() && geometry->getDimension() == 2) {
                auto copy = std::unique_ptr<OGRGeometry>(geometry->clone());
                const auto system = static_cast<int>(number(*feature, "MARSYS").value_or(0));
                if (copy) buoyage_systems_.emplace_back(system, std::move(copy));
            }
        }
        layer.ResetReading();
    }

    void read(std::string_view acronym, const OGRFeature& feature, const ChartFeature& object, EncStandard standard,
              std::uint32_t source_record) {
        current_feature_ = &object;
        current_standard_ = standard;
        source_record_ = source_record;
        const auto* geometry = feature.GetGeometryRef();
        if (!geometry || geometry->IsEmpty()) {
            return;
        }
        const auto primitive = static_cast<int>(number(feature, "PRIM").value_or(0));
        if (patterns_ && primitive >= 2 && primitive <= 3 && underwater_hazard(acronym)) {
            // Hazard portrayal needs the deepest surrounding depth over its full geometry.
            // Capture the geometry and anchor now, then style it after the depth index runs.
            const auto first = scene_.points.size();
            read_geometry(*geometry, acronym, feature, {.surface_symbol = true});
            const auto end = scene_.points.size();
            if (end != first) {
                Feature source(feature.Clone(), OGRFeature::DestroyFeature);
                if (!source) {
                    throw std::runtime_error("Could not retain S-57 hazard geometry");
                }
                deferred_hazards_.push_back({std::move(source), first, end, primitive});
            }
            return;
        }
        auto style = style_for(acronym, feature, patterns_, safety_contour_);
        if (patterns_ && acronym != "NEWOBJ") {
            style.fill = patterns_->palette.from_day(style.fill);
            style.edge = patterns_->palette.from_day(style.edge);
        }
        std::vector<std::string> commands;
        ApproximateBoundary approximate;
        const bool safety_line = acronym == "DEPCNT" && number(feature, "VALDCO") == safety_contour_;
        // S-57 Group 1 provides continuous land/water coverage and the
        // safety contour remains available as the view scale changes.
        style.max_scale = safety_line || number(feature, "GRUP") == 1 ? 0 : feature_scale_limit(feature);
        if (patterns_ && patterns_->geometry_portrayal && primitive >= 2 && primitive <= 3 &&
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
        const auto name = !settings_.chart_one && primitive >= 2 && primitive <= 3 &&
                                  geographic_name_class(acronym)
            ? encoded_feature_name(text_field(feature, "OBJNAM"), text_field(feature, "NOBJNM"))
            : std::string{};
        if (name.empty()) {
            read_geometry(*geometry, acronym, feature, style);
            return;
        }

        PlaceName placement;
        style.place_name = &placement;
        PositionedText name_text{.label = name, .offset_y = 0};
        const auto berth_name = acronym == "ACHBRT" ? "Nr " + name : std::string{};
        bool has_catalogue_style = false;
        std::erase_if(style.catalogue_text, [&](const PositionedText& text) {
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
            if (layout_ && (category == 1 || category == 2)) {
                record_coverage(polygon, category == 1 ? layout_->data_coverage : layout_->no_data_coverage);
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

    EncScene finish() && {
        {
            // Depth areas and hazard shapes are no longer needed once the
            // catalogue's surrounding-depth attributes have been derived.
            auto depths = std::move(surrounding_depths_);
            depths.apply(scene_.points);
        }
        paint_deferred_hazards();
        if (geometry_bounds_.empty()) {
            throw std::runtime_error("The S-57 cell has no supported drawable geometry");
        }
        scene_.bounds = coverage_.empty() ? geometry_bounds_.frame() : coverage_.frame();
        if (layout_) {
            layout_->geometry_bounds = geometry_bounds_.frame();
        }
        scene_.triangles = flatten(triangles_, std::move(strokes_));
        scene_.lines = flatten(lines_);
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
    using Batches = std::array<std::vector<ChartVertex>, static_cast<std::size_t>(Pass::count)>;

    struct DeferredHazard {
        Feature feature;
        std::size_t first_point;
        std::size_t end_point;
        int primitive;
    };

    ApproximateBoundary approximate_boundary(const OGRFeature& source, const EncPoint& source_attributes,
                                             int primitive, bool safety_line = false) {
        ApproximateBoundary result;
        result.segments = linked_approximate_segments(source, approximate_edges_);
        if (result.segments.empty()) return result;
        // One official rule evaluation supplies the stroke for all of the
        // approximate segments. Retain normal placement and fills on the whole feature.
        auto attributes = source_attributes;
        attributes.attributes.emplace_back("QUAPOS", "4");
        const auto category = number(source, "CATOBS");
        if (attributes.acronym == "OBSTRN" && primitive == 3 && category == 7) {
            if (const auto stroke = patterns_->lines.find("LOWACC41"); stroke != patterns_->lines.end()) {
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

    void resolve_catalogue_style(const EncPoint& feature, int primitive, std::vector<std::string>& commands,
                                 Style& style, bool safety_line = false) {
        try {
            commands = patterns_->geometry_portrayal->commands(feature, primitive);
            auto resolved = expand_catalogue_commands(*patterns_, commands, style.pass,
                settings_.shallow_pattern, settings_.show_contour_labels || safety_line);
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
            std::vector<std::string> commands;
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
            std::erase_if(scene_.points, [](const EncPoint& point) { return point.acronym.empty(); });
        }
    }

    void record_coverage(const OGRPolygon& source, std::vector<std::vector<std::uint8_t>>& records) {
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
        auto& bytes = records.emplace_back(projected.WkbSize());
        const OGRGeometry& geometry = projected;
        if (geometry.exportToWkb(wkbNDR, bytes.data()) != OGRERR_NONE) {
            throw std::runtime_error("Cannot encode S-57 coverage geometry");
        }
    }

    static std::vector<ChartVertex> flatten(Batches& batches, std::vector<ChartVertex> strokes = {}) {
        const auto first = std::ranges::find_if(batches, [](const auto& batch) { return !batch.empty(); });
        std::size_t count = strokes.size();
        for (auto batch = first; batch != batches.end(); ++batch) count += batch->size();
        if (first == batches.end() && strokes.capacity() == count) return strokes;

        // Reuse the first pass if it already fits the compact output.
        // Reserve space for the trailing strokes during the same allocation.
        std::vector<ChartVertex> output;
        if (first != batches.end() && first->capacity() == count) output = std::move(*first);
        output.reserve(count);
        for (auto batch = first; batch != batches.end(); ++batch) {
            output.insert(output.end(), batch->begin(), batch->end());
            *batch = std::vector<ChartVertex>{};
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
                    if (style.place_name && style.place_name->consider(center, length) && acronym == "FAIRWY") {
                        const auto spacing = fairway_label_spacing_mm * metres_per_mm_;
                        const auto sections = fairway_sections(length, spacing);
                        for (int section = 0; sections > 1 && section < sections; ++section) {
                            OGRPoint alternate;
                            projected.Value(length * (section + 0.5) / sections, &alternate);
                            style.place_name->repeat({alternate.getX(), alternate.getY()}, spacing);
                        }
                    }
                    catalogue_marks(center, feature, style);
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
                    .max_scale = feature_scale_limit(feature), .source_record = source_record_};
                if (patterns_) {
                    sounding.vertical_quality = list_flags(feature, "QUASOU");
                    sounding.vertical_technique = list_flags(feature, "TECSOU");
                    sounding.status = list_flags(feature, "STATUS");
                    sounding.horizontal_quality = linked_node_quality(feature, node_qualities_);
                }
                scene_.soundings.push_back(sounding);
            }
            return;
        }
        const auto id = symbol(position, acronym, feature);
        if (underwater_hazard(acronym)) {
            const auto ctx = geos_.context;
            GeosGeometry shape(GEOSGeom_createPointFromXY_r(ctx, position.x, position.y), GeosDeleter{ctx});
            if (shape) {
                surrounding_depths_.hazard(std::move(shape), id);
            }
        }
    }

    EncPoint feature_point(XY position, std::string_view acronym, const OGRFeature& feature) const {
        EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y),
                       std::string(acronym), {}};
        point.safety_contour = safety_contour_;
        point.native_s101 = current_standard_ == EncStandard::s101;
        point.source_record = source_record_;
        if (current_feature_ && !current_feature_->type.empty()) point.s101_type = current_feature_->type;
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
            point.attributes.emplace_back(name, legacy_text(feature, i));
        }
        if (settings_.chart_one) {
            point.attributes.emplace_back("PORTRAYAL_METRES_PER_MM", std::to_string(metres_per_mm_));
        }
        if (acronym == "NEWOBJ" && !buoyage_systems_.empty()) {
            const auto* geometry = feature.GetGeometryRef();
            if (geometry && wkbFlatten(geometry->getGeometryType()) == wkbPoint) {
                std::optional<int> system;
                for (const auto& [category, area] : buoyage_systems_) {
                    if (!area->Intersects(geometry)) continue;
                    if (system && *system != category) {
                        system.reset();
                        break;
                    }
                    system = category;
                }
                if (system == 1 || system == 2) {
                    point.attributes.emplace_back("PORTRAYAL_BUOYAGE_SYSTEM", std::to_string(*system));
                }
            }
        }
        if (acronym == "LIGHTS" && current_standard_ == EncStandard::s57) {
            int types_count{}, ids_count{};
            const auto* types = feature.GetFieldAsIntegerList("NAME_RCNM", &types_count);
            const auto* ids = feature.GetFieldAsIntegerList("NAME_RCID", &ids_count);
            if (types_count == 1 && ids_count == 1 && types[0] == 110 && ids[0] > 0) {
                point.attributes.emplace_back("PORTRAYAL_LIGHT_NODE", std::to_string(ids[0]));
            }
        }
        return point;
    }

    std::size_t symbol(XY position, std::string_view acronym, const OGRFeature& feature) {
        geometry_bounds_.include(position);
        scene_.points.push_back(feature_point(position, acronym, feature));
        return scene_.points.size() - 1;
    }

    void add_chart_instruction(XY position, const OGRFeature& feature, std::string instruction,
                               bool catalogue_text = false, float max_scale = 0,
                               std::string_view place_name = {}, std::string_view place_class = {}) {
        EncPoint point{static_cast<float>(position.x), static_cast<float>(position.y), "NEWOBJ", {}};
        point.source_record = source_record_;
        point.attributes.emplace_back("SYMINS", std::move(instruction));
        if (catalogue_text) {
            point.attributes.emplace_back("S101_TEXT", "1");
        }
        if (!place_name.empty()) {
            point.attributes.emplace_back("ENC_PLACE_NAME", place_name);
            point.attributes.emplace_back("ENC_PLACE_CLASS", place_class);
        }
        const auto scamin = stricter_scale_limit(feature_scale_limit(feature), max_scale);
        if (scamin > 0) {
            point.attributes.emplace_back("SCAMIN", std::to_string(scamin));
        }
        geometry_bounds_.include(position);
        scene_.points.push_back(std::move(point));
    }

    void catalogue_marks(XY center, const OGRFeature& feature, const Style& style) {
        for (const auto& mark : style.catalogue_symbols) {
            const auto offset_x = mark.offset_x * metres_per_mm_;
            const auto offset_y = mark.offset_y * metres_per_mm_;
            const auto angle = std::fmod(std::fmod(mark.rotation, 360.0) + 360.0, 360.0);
            add_chart_instruction({center.x + offset_x, center.y + offset_y}, feature,
                "SY(" + std::string(mark.glyph) + ',' + std::to_string(angle) + ')', false, mark.max_scale);
        }
        std::string text_block;
        float text_scale{};
        for (const auto& text : style.catalogue_text) {
            const auto instruction = catalogue_text_instruction(text);
            if (instruction.empty()) continue;
            if (!text_block.empty() && text.max_scale != text_scale) {
                add_chart_instruction(center, feature, std::move(text_block), true, text_scale);
                text_block.clear();
            }
            if (!text_block.empty()) text_block += ';';
            text_block += instruction;
            text_scale = text.max_scale;
        }
        if (!text_block.empty()) {
            add_chart_instruction(center, feature, std::move(text_block), true, text_scale);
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
            const auto definition = patterns_->lines.find(std::string(style.complex_line));
            if (definition != patterns_->lines.end()) {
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
                               style.width_mm * metres_per_mm_, style.max_scale);
            }
            return;
        }
        if (!style.edge || source.getNumPoints() < 2) {
            return;
        }
        auto& output = lines_[static_cast<std::size_t>(style.pass)];
        XY previous = project(source, 0);
        for (int i = 1; i < source.getNumPoints(); ++i) {
            const auto current = project(source, i);
            if (finite(previous) && finite(current) &&
                (current.x != previous.x || current.y != previous.y)) {
                output.push_back(vertex(previous, style.edge, style.max_scale));
                output.push_back(vertex(current, style.edge, style.max_scale));
                geometry_bounds_.include(previous);
                geometry_bounds_.include(current);
            }
            previous = current;
        }
    }

    void motif(XY location, const std::string& glyph, float max_scale, double rotation = 0,
               std::optional<ChartBounds> clip = std::nullopt, SymbolClipTriangle triangle = {}) {
        scene_.points.push_back({static_cast<float>(location.x), static_cast<float>(location.y),
                                 "NEWOBJ", {},
                                 EncMotif{.glyph = glyph,
                                          .metres_per_mm = static_cast<float>(metres_per_mm_),
                                          .rotation_degrees = static_cast<float>(rotation),
                                          .clip = clip,
                                          .clip_triangle = triangle,
                                          .max_scale = max_scale}});
        scene_.points.back().source_record = source_record_;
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
            strokes_.push_back(rendered);
        }
        geometry_bounds_.include(start);
        geometry_bounds_.include(end);
    }

    void line_stroke(const OGRLineString& source, const Chart1Stroke& stroke, float feature_limit,
                     Color override_color = 0) {
        const auto interval = stroke.interval * metres_per_mm_;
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
            const auto offset = stroke.offset * metres_per_mm_;
            const auto point_at = [&](double distance) {
                return XY{start.x + distance * along.x - offset * along.y,
                          start.y + distance * along.y + offset * along.x};
            };
            const auto pen_width = stroke.width * metres_per_mm_;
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
                        const auto begin = repeat + dash.start * metres_per_mm_;
                        const auto finish = begin + dash.length * metres_per_mm_;
                        const auto visible_start = std::max(begin, accumulated);
                        const auto visible_end = std::min(finish, end_distance);
                        if (visible_start < visible_end) {
                            stroke_segment(point_at(visible_start - accumulated),
                                           point_at(visible_end - accumulated), color, pen_width, max_scale);
                        }
                    }
                    for (const auto& glyph : stroke.symbols) {
                        const auto glyph_position = repeat + glyph.position * metres_per_mm_;
                        if (!glyph.glyph.empty() && glyph_position >= accumulated && glyph_position < end_distance) {
                            motif(point_at(glyph_position - accumulated), glyph.glyph, max_scale, rotation);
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
        OGRPolygon projected;
        if (!add_projected_ring(projected, *exterior)) {
            rejected_polygons_ += style.fill != 0;
            return;
        }
        for (int i = 0; i < source.getNumInteriorRings(); ++i) {
            if (!add_projected_ring(projected, *source.getInteriorRing(i))) {
                rejected_polygons_ += style.fill != 0;
                return;
            }
        }
        fill_and_symbol(projected, acronym, feature, style);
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
        auto ring = std::make_unique<OGRLinearRing>();
        for (int i = 0; i < source.getNumPoints(); ++i) {
            auto position = project(source, i);
            if (!finite(position)) {
                return false;
            }
            if (match_vertices) {
                position = {static_cast<float>(position.x), static_cast<float>(position.y)};
            }
            if (i == 0 || position.x != ring->getX(ring->getNumPoints() - 1) ||
                          position.y != ring->getY(ring->getNumPoints() - 1)) {
                ring->addPoint(position.x, position.y);
            }
        }
        ring->closeRings();
        if (ring->getNumPoints() < 4) {
            return false;
        }
        return polygon.addRingDirectly(ring.release()) == OGRERR_NONE;
    }

    void fill_and_symbol(const OGRPolygon& polygon, std::string_view acronym,
                         const OGRFeature& feature, const Style& style) {
        const auto ctx = geos_.context;
        GeosGeometry shape(polygon.exportToGEOS(ctx), GeosDeleter{ctx});
        if (!shape) {
            rejected_polygons_ += style.fill != 0;
            return;
        }

        if (patterns_) {
            const auto paint_pattern = [&](std::string_view name, float rule_limit) {
                if (const auto pattern = patterns_->fills.find(std::string(name)); pattern != patterns_->fills.end()) {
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

        if (style.fill) {
            GeosGeometry triangulation(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()),
                                       GeosDeleter{ctx});
            if (!triangulation) {
                GeosGeometry repaired(GEOSMakeValid_r(ctx, shape.get()), GeosDeleter{ctx});
                if (repaired) {
                    shape = std::move(repaired);
                    triangulation.reset(GEOSConstrainedDelaunayTriangulation_r(ctx, shape.get()));
                }
            }
            auto& output = triangles_[static_cast<std::size_t>(style.pass)];
            const auto start = output.size();
            if (triangulation) {
                append_triangles(triangulation.get(), style.fill,
                                 stricter_scale_limit(style.max_scale, style.fill_max_scale), output);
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
                catalogue_marks(position, feature, style);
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
                motif(center, pattern.glyph, max_scale, 0, clip);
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
                motif(center, pattern.glyph, max_scale, 0, clip);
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
                        motif(center, pattern.glyph, max_scale, 0, clip, triangle);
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
            const auto id = symbol(position, acronym, feature);
            if (underwater_hazard(acronym)) {
                surrounding_depths_.hazard(std::move(shape), id);
            }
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
                          std::vector<ChartVertex>& output) {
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
    std::uint32_t source_record_{};
    EncStandard current_standard_{EncStandard::s57};
    std::vector<std::pair<int, std::unique_ptr<OGRGeometry>>> buoyage_systems_;
    Geos geos_;
    SurroundingDepths surrounding_depths_;
    Bounds coverage_;
    Bounds geometry_bounds_;
    Batches triangles_;
    Batches lines_;
    std::vector<ChartVertex> strokes_;
    EncScene scene_;
    EncCellLayout* layout_;
    const Chart1Patterns* patterns_;
    double metres_per_mm_;
    const PortrayalSettings& settings_;
    double safety_contour_;
    const ApproximateEdges& approximate_edges_;
    const NodeQualities& node_qualities_;
    std::unordered_set<std::string> unsupported_geometry_rules_;
    std::unordered_set<std::string> fallback_classes_;
    std::vector<DeferredHazard> deferred_hazards_;
    std::size_t catalogue_geometries_{};
    std::size_t fallback_geometries_{};
    std::size_t rejected_polygons_{};
};

bool drawable_layer(std::string_view name) {
    return name != "DSID" && name != "IsolatedNode" && name != "ConnectedNode" &&
        name != "Edge" && name != "Face" && !name.starts_with("M_") && !name.starts_with("$");
}

class SectorLightRelationships {
public:
    void observe(std::string_view acronym, const OGRFeature& feature) {
        // S-57 UOC §12.1 allows a LIGHTS record itself to be the master when
        // the underlying structure is unknown. Other aid structures may be
        // point, curve or surface features.
        constexpr std::array<std::string_view, 20> structures{
            "BRIDGE", "BUISGL", "CRANES", "DAYMAR", "FLODOC", "FORSTC", "FSHFAC", "HULKES",
            "LITFLT", "LITVES", "LNDMRK", "MORFAC", "OFSPLF", "PILPNT", "PONTON", "PYLONS",
            "OBSTRN", "SILTNK", "SLCONS", "WRECKS",
        };
        const bool collection = acronym == "C_AGGR";
        const bool light = acronym == "LIGHTS";
        if (!collection && !light && !acronym.starts_with("BOY") && !acronym.starts_with("BCN") &&
            std::ranges::find(structures, acronym) == structures.end()) {
            return;
        }
        const std::string_view owner = feature.GetFieldAsString("LNAM");
        if (owner.empty()) return;
        const auto* references = feature.GetFieldAsStringList("LNAM_REFS");
        int count{};
        const auto* roles = feature.GetFieldAsIntegerList("FFPT_RIND", &count);
        if (count == 0 || CSLCount(references) != count) return;
        const auto expected = collection ? 3 : 2;
        if (!std::ranges::all_of(std::span(roles, static_cast<std::size_t>(count)),
                                 [expected](int role) { return role == expected; })) {
            return;
        }
        auto& associations = collection ? ranges_ : structures_;
        for (int i = 0; i < count; ++i) {
            if (*references[i] != '\0' && references[i] != owner) assign(associations, references[i], owner);
        }
        if (light) assign(structures_, std::string(owner), owner);
    }

    void apply(std::span<EncPoint> points, std::string_view cell) const {
        for (auto& point : points) {
            if (point.acronym != "LIGHTS") continue;
            const auto field = [&](std::string_view name) -> std::string_view {
                const auto it = std::ranges::find(point.attributes, name,
                                                   &std::pair<std::string, std::string>::first);
                return it == point.attributes.end() ? std::string_view{} : it->second;
            };
            const auto node = field("PORTRAYAL_LIGHT_NODE");
            if (node.empty()) continue;
            const std::string id(field("LNAM"));
            const auto structure = structures_.find(id);
            if (structure == structures_.end() || structure->second.empty()) continue;
            const auto range = ranges_.find(id);
            if (range != ranges_.end() && range->second.empty()) continue;
            auto key = std::string(cell) + '/' + structure->second + '/' + std::string(node);
            if (range != ranges_.end()) key += '/' + range->second;
            point.attributes.emplace_back("PORTRAYAL_SECTOR_GROUP", std::move(key));
        }
    }

private:
    using Associations = std::unordered_map<std::string, std::string>;

    static void assign(Associations& associations, std::string member, std::string_view owner) {
        const auto [found, inserted] = associations.try_emplace(std::move(member), owner);
        // More than one master or range is ambiguous. Retain an empty marker
        // so further references cannot resolve the conflict by read order.
        if (!inserted && found->second != owner) found->second.clear();
    }

    Associations structures_;
    Associations ranges_;
};

XY find_reference(const ChartDataset& dataset) {
    const auto suitable = [&](const ChartFeature& object, bool coverage) {
        if (!object.bounds || object.kind != RecordKind::feature) return false;
        const auto acronym = portrayalAcronym(object, dataset.metadata.standard);
        if (!coverage) return drawable_layer(acronym);
        if (acronym != "M_COVR") return false;
        const auto* field = featureAttribute(object.sourceAttributes, "CATCOV");
        return !field || attributeText(*field) != "2";
    };
    for (const auto coverage : {true, false}) {
        for (const auto& object : dataset.features) {
            if (!suitable(object, coverage)) continue;
            const auto& bounds = *object.bounds;
            return {bounds.maxX - bounds.minX > 180 ? bounds.maxX : (bounds.minX + bounds.maxX) / 2,
                    (bounds.minY + bounds.maxY) / 2};
        }
    }
    throw std::runtime_error("The ENC cell contains no geographic geometry");
}

double effective_safety_contour(const ChartDataset& dataset, double requested) {
    double best = std::numeric_limits<double>::infinity();
    for (const auto& object : dataset.features) {
        if (object.type != "DepthContour") continue;
        const auto* attribute = featureAttribute(object.attributes, "valueOfDepthContour");
        if (!attribute) continue;
        double depth{};
        if (const auto* real = std::get_if<double>(attribute)) depth = *real;
        else if (const auto* integer = std::get_if<std::int64_t>(attribute)) depth = *integer;
        else continue;
        if (depth >= requested && depth < best) {
            best = depth;
            if (best == requested) break;
        }
    }
    return std::isfinite(best) ? best : requested;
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
    const auto& cell_id = ingested->metadata.cell;
    const auto s57 = standard == EncStandard::s57;
    EncOrigin origin;
    if (layout && layout->origin) {
        origin = *layout->origin;
    } else {
        const auto position = find_reference(*ingested);
        origin = {position.x, position.y};
    }
    const auto scale = ingested->metadata.compilationScale;
    const auto metres_per_mm = scale >= 1000 ? scale / 1000.0 : 14.0;
    if (layout) {
        layout->origin = origin;
        layout->data_coverage.clear();
        layout->no_data_coverage.clear();
        layout->metres_per_mm = metres_per_mm;
        layout->usage_band = ingested->metadata.usageBand;
    }
    const auto safety_contour = effective_safety_contour(*ingested, settings.safety_contour);
    if (safety_contour != settings.safety_contour) {
        std::clog << cell_id << " uses the next deeper safety contour " << safety_contour
                  << " m (requested " << settings.safety_contour << " m)\n";
    }
    if (patterns && patterns->geometry_portrayal) {
        patterns->geometry_portrayal->set_safety_contour(safety_contour);
    }
    const auto approximate_edges = s57 && patterns && patterns->geometry_portrayal
        ? index_approximate_edges(*input) : ApproximateEdges{};
    const auto node_qualities = s57 && patterns ? index_node_qualities(*input) : NodeQualities{};
    GeometryReader reader(Projection(origin.longitude, origin.latitude), layout, patterns, metres_per_mm,
                          settings, safety_contour, approximate_edges, node_qualities);
    if (s57 && input->GetLayerByName("NEWOBJ")) {
        if (auto* systems = input->GetLayerByName("M_NSYS")) {
            reader.read_buoyage_systems(*systems);
        }
    }
    const bool quality_examples = settings.chart_one && cell_id == "AA5C1HIO";
    const bool data_quality = settings.data_quality.value_or(quality_examples);
    auto* systems = s57 && settings.chart_one ? input->GetLayerByName("M_NSYS") : nullptr;
    const bool chart1Metadata = systems && systems->GetFeatureCount() > 1;
    SectorLightRelationships light_relationships;
    PortrayalRejections rejected;
    if (ingested->features.size() > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("ENC dataset has too many records for portrayal");
    }
    for (std::size_t index = 0; index < ingested->features.size(); ++index) {
        const auto& object = ingested->features[index];
        if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
        if (object.kind != RecordKind::feature) continue;
        const auto acronym = portrayalAcronym(object, standard);
        if (acronym != "M_COVR" && acronym != "M_QUAL" && !drawable_layer(acronym) &&
            !(chart1Metadata && acronym == "M_NSYS")) {
            continue;
        }
        const auto feature = makePortrayalRecord(object, standard, *input);
        if (acronym == "M_COVR") {
            if (const auto* geometry = feature->GetGeometryRef()) {
                const auto category = number(*feature, "CATCOV").value_or(1);
                reader.include_coverage(*geometry, static_cast<int>(category));
            }
            continue;
        }
        if (!visible_on_dates(*feature, settings.date_range)) {
            ++rejected.date;
            continue;
        }
        if (s57) light_relationships.observe(acronym, *feature);
        const auto* geometry = feature->GetGeometryRef();
        const bool paper_isogon = settings.paper_isogonics && acronym == "MAGVAR" &&
            geometry && geometry->getDimension() == 1 &&
            std::abs(number(*feature, "VALMAG").value_or(181)) <= 180;
        if (feature_info || paper_isogon) {
            reader.inspect(cell_id, acronym, *feature, paper_isogon);
        }
        if (!paper_isogon) {
            if (acronym == "M_QUAL" && !data_quality) ++rejected.category;
            else reader.read(acronym, *feature, object, standard, static_cast<std::uint32_t>(index + 1));
        }
    }
    if (s57 && patterns) {
        for_each_safety_boundary(*input, safety_contour, [&](const OGRLineString& edge, bool dashed) {
            reader.add_safety_boundary(edge, dashed);
        });
    }
    auto scene = std::move(reader).finish();
    light_relationships.apply(scene.points, cell_id);
    scene.rejected = rejected;
    scene.origin = origin;
    scene.compilation_scale = static_cast<float>(metres_per_mm * 1000.0);
    return scene;
}

} // namespace chart
