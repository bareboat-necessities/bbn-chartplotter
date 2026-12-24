/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_text.hpp"
#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

void Bounds::include(XY point) {
    const auto x = static_cast<float>(point.x);
    const auto y = static_cast<float>(point.y);
    bounds_.min_x = std::min(bounds_.min_x, x);
    bounds_.min_y = std::min(bounds_.min_y, y);
    bounds_.max_x = std::max(bounds_.max_x, x);
    bounds_.max_y = std::max(bounds_.max_y, y);
}

ChartBounds Bounds::frame() const {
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

bool finite(XY point) {
    return std::isfinite(point.x) && std::isfinite(point.y);
}

void ProjectFeature::visit(OGRPoint* point) {
    const auto coordinate = projection_(point->getX(), point->getY());
    if (finite(coordinate)) {
        point->setX(coordinate.x);
        point->setY(coordinate.y);
    } else {
        valid = false;
    }
}

double minimum_scale(const ChartRow& feature) {
    return std::max(0.0, feature.native() ? feature.source().scaleMinimum : number(feature, "SCAMIN").value_or(0));
}

float feature_scale_limit(const ChartRow& feature) { return static_cast<float>(minimum_scale(feature)); }

bool record_field(std::string_view name) {
    constexpr std::string_view fields[]{
        "RCID", "GRUP", "OBJL", "RVER", "AGEN", "FIDN", "FIDS", "FFPT_RIND",
        "NAME_RCNM", "NAME_RCID", "ORNT", "USAG", "MASK",
    };
    return std::ranges::find(fields, name) != std::end(fields);
}

std::string feature_name(const ChartRow& feature, std::string_view language) {
    if (feature.native() && !feature.source().sourceType.starts_with("osea:")) {
        return encoded_feature_name(displayedName(feature.attributes(), language));
    }
    return encoded_feature_name(text_field(feature, "OBJNAM"), text_field(feature, "NOBJNM"));
}

bool visible_on_dates(const ChartRow& feature, const std::optional<PortrayalDateRange>& selection) {
    if (!selection) return true;
    FeatureDates dates{text_field(feature, "DATSTA"), text_field(feature, "DATEND"),
                       text_field(feature, "PERSTA"), text_field(feature, "PEREND")};
    // An S-101 feature may have several seasons.
    const auto season = [&](int index, const char* part) -> std::string_view {
        const auto* value = featureAttribute(feature.attributes(), "periodicDateRange[" + std::to_string(index) + part);
        const auto* text = value ? std::get_if<std::string>(value) : nullptr;
        return text ? std::string_view(*text) : std::string_view{};
    };
    if (feature.native() && !season(1, "].dateStart").empty()) {
        for (int i = 1; !(dates.seasonal_start = season(i, "].dateStart")).empty(); ++i) {
            dates.seasonal_end = season(i, "].dateEnd");
            if (date_portrayal(dates, selection).visible) return true;
        }
        return false;
    }
    return date_portrayal(dates, selection).visible;
}

Color depth_color(const ChartRow& feature, const PortrayalSettings& settings, double safety_contour) {
    const auto minimum = number(feature, "DRVAL1");
    const auto maximum = number(feature, "DRVAL2");
    if (!minimum && !maximum) {
        return no_data;
    }
    if ((minimum && *minimum < 0) || (maximum && *maximum <= 0)) return intertidal;
    switch (depthShade(minimum.value_or(maximum.value_or(0)), maximum, settings, safety_contour)) {
    case DepthShade::veryShallow: return shallow_water;
    case DepthShade::mediumShallow: return rgba(130, 202, 255);
    case DepthShade::mediumDeep: return rgba(167, 217, 251);
    case DepthShade::deep: return deep_water;
    }
    return no_data;
}

bool PlaceName::consider(XY position, double size) {
    if (finite(position) && size > extent) {
        anchor = position;
        extent = size;
        repeats.clear();
        return true;
    }
    return false;
}

void PlaceName::repeat(XY position, double spacing) {
    const auto nearby = [&](XY existing) {
        return std::hypot(position.x - existing.x, position.y - existing.y) < 0.75 * spacing;
    };
    if (finite(position) && !nearby(*anchor) && std::ranges::none_of(repeats, nearby)) {
        repeats.push_back(position);
    }
}

int fairway_sections(double span, double spacing) {
    // Leave room for the name at compilation scale and cap work on very long channels.
    constexpr int max_sections = 5;
    return std::max(1, static_cast<int>(std::min(span / spacing, static_cast<double>(max_sections))));
}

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
        (text.magenta ? "CHMGD" : "CHBLK") + ",23" +
        (text.rotation == 0 ? "" : ',' + std::to_string(text.rotation)) + ')';
}

Color chart_one_color(std::string_view token, const Chart1Patterns* patterns) {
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

Style chart_one_style(const ChartRow& feature, const Chart1Patterns* patterns) {
    auto instructions = text_field(feature, "SYMINS");
    Style style{0, 0, Pass::hazards};
    if (instructions.empty()) {
        // S-52 SYMINS02 defines distinct defaults for curves and surfaces.
        const auto primitive = feature.primitive();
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

Style style_for(std::string_view acronym, const ChartRow& feature, const Chart1Patterns* patterns,
                const PortrayalSettings& settings, double safety_contour) {
    if (acronym == "NEWOBJ") {
        return chart_one_style(feature, patterns);
    }
    if (acronym == "DEPARE") {
        return {depth_color(feature, settings, safety_contour), 0, Pass::water};
    }
    if (acronym == "DRGARE") {
        return {depth_color(feature, settings, safety_contour), contour, Pass::structures};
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

std::uint32_t list_flags(const ChartRow& feature, Field field) {
    const auto* value = feature.value(field);
    if (!value) return 0;
    const auto encoded = portrayalText(*value);
    std::string_view values = encoded;
    std::uint32_t flags = 0;
    while (!values.empty()) {
        const auto token = take_token(values, ',');
        int code{};
        const auto* end = token.data() + token.size();
        const auto result = std::from_chars(token.data(), end, code);
        if (result.ec != std::errc{} || result.ptr != end || code <= 0 || code >= 32) {
            continue;
        }
        if (!feature.native() && field.s57 == "TECSOU") code = s101VerticalTechnique(code);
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

// The catalogue draws every maritime limit as the same grey dash. OSM adds
// state and municipal limits, so set the national zones apart from them.
// Land borders are AdministrationArea too and keep the catalogue line.
bool osea_cave(std::string_view categories) {
    return (',' + std::string(categories) + ',').find(",18,") != std::string::npos;
}

std::string osea_cave_label(std::string_view name) {
    if (name.empty()) return "Cave";
    std::string lower(name);
    std::ranges::transform(lower, lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return std::string(name) + (lower.find("cave") == std::string::npos ? " (cave)" : "");
}

std::optional<Chart1Stroke> osea_limit_stroke(std::string_view acronym, const std::vector<FeatureAttribute>& source) {
    if (acronym == "TESARE" || acronym == "CONZNE" || acronym == "EXEZNE" || acronym == "COSARE") {
        Chart1Stroke stroke{.color = "CHGRD", .width = acronym == "TESARE" ? 0.48 : 0.32};
        stroke.interval = 7.2;
        stroke.dashes = {{0, 4.2}, {5.4, 0.6}};
        return stroke;
    }
    if (acronym == "STSLNE") return simple_stroke("dash,0.20,CHGRF");
    if (acronym == "ADMARE") {
        const auto* boundary = featureAttribute(source, "boundary");
        if (featureAttribute(source, "maritime") || (boundary && attributeText(*boundary) == "maritime"))
            return simple_stroke("dot,0.20,CHGRF");
    }
    return std::nullopt;
}

Style expand_catalogue_commands(const Chart1Patterns& patterns, std::span<const std::string> commands,
                                Pass pass, bool shallow_pattern, bool contour_label,
                                SoundingUnit depth_unit) {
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
            } else if (verb == "TextPlacement") {
                XY anchor{};
                anchor.x = numeric_token(take_token(argument, ',')).value_or(0);
                anchor.y = numeric_token(take_token(argument, ',')).value_or(0);
                text.anchor = anchor;
                text.rotation = numeric_token(argument).value_or(0);
            } else if (verb == "TextVerticalOffset") {
                text.offset_y = placement.offset_y + numeric_token(argument).value_or(0);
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

} // namespace native_enc_detail

} // namespace chart
