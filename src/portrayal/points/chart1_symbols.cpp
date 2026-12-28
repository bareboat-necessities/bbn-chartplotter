/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

bool label(SymbolOutput& output, const EncPoint& point, const Chart1PointInstruction& command,
           float max_scale, std::optional<TextAnchor> anchor) {
    const auto at = anchor.value_or(TextAnchor{point.x, point.y});
    const auto& font = chart1_font_metrics();
    // S-52 specifies the height of a capital letter, while the S-101 font
    // size is an em size. Both paths use the same nominal glyph atlas.
    const auto reference_size = command.s52_text ? font.cap_height_mm : chart1_reference_text_mm;
    const auto scale = command.text_body_mm / reference_size;
    struct Glyph {
        std::string name;
        float advance_mm;
    };
    std::vector<Glyph> glyphs;
    glyphs.reserve(command.text.size());
    float width_mm = 0.0F;
    for (auto code : chart1_label_codes(command.text)) {
        auto name = chart1_glyph_name(code, command.magenta);
        const auto advance = output.atlas.symbols.at(name).advance * scale / portrayal_pixels_per_mm;
        if (code == U' ') {
            name.clear();
        }
        glyphs.push_back({std::move(name), advance});
        width_mm += advance;
    }
    float left = command.offset_x_mm;
    if (command.horizontal_justification == 1) {
        left -= width_mm / 2.0F;
    } else if (command.horizontal_justification == 2) {
        left -= width_mm;
    }
    const auto ascent = command.s52_text ? font.cap_height_mm : font.ascent_mm;
    const auto descent = command.s52_text ? 0.0F : font.descent_mm;
    float baseline = command.offset_y_mm - ascent * scale;
    if (command.vertical_justification == 1) {
        baseline = command.offset_y_mm + descent * scale;
    } else if (command.vertical_justification == 2) {
        baseline = command.offset_y_mm + (descent - ascent) * scale / 2.0F;
    }
    auto world_scale = point.world_units_per_pixel;
    if (command.s52_text && world_scale == 0.0F) {
        // Keep the layout of synthetic labels when fitting a detail chart below
        // its compilation scale. At native zoom they retain their physical size.
        const auto metres_per_mm = number<float>(get(point, "PORTRAYAL_METRES_PER_MM")).value_or(0.0F);
        world_scale = -metres_per_mm / portrayal_pixels_per_mm;
    }
    const auto turn = command.rotation_degrees * rad_per_degree;
    bool drawn = false;
    for (const auto& glyph : glyphs) {
        if (!glyph.name.empty()) {
            float x = left;
            float y = baseline;
            if (turn != 0) {
                // Turn the line of text clockwise about its anchor.
                const auto dx = left - command.offset_x_mm;
                const auto dy = baseline - command.offset_y_mm;
                x = command.offset_x_mm + std::cos(turn) * dx + std::sin(turn) * dy;
                y = command.offset_y_mm + std::cos(turn) * dy - std::sin(turn) * dx;
            }
            drawn |= output.emit(glyph.name, at.x, at.y, {.priority = text_layer, .x = x,
                .y = y, .rotation_degrees = command.rotation_degrees, .max_scale = max_scale, .scale = scale,
                .world_units_per_pixel = world_scale});
        }
        left += glyph.advance_mm;
    }
    return drawn;
}

void chart1_symbols(SymbolOutput& output, Rules& rules, const EncPoint& point, float max_scale, bool chart1,
                    bool inland) {
    const auto first = output.layers[text_layer].size();
    const auto unitIndex = number<std::size_t>(get(point, "S101_DEPTH_UNIT"));
    const auto unit = unitIndex && *unitIndex < soundingUnits.size() ? soundingUnits[*unitIndex] : SoundingUnit::any;
    bool drawn = false;
    bool drawn_symbol = false;
    bool has_info_symbol = false;
    for (const auto& command : parse_chart1_point_instructions(get(point, "SYMINS"),
                                                               get(point, "S101_TEXT").empty())) {
        if (!command.symbol.empty()) {
            has_info_symbol |= command.symbol == "INFORM01";
            const auto emitted = output.emit(command.symbol, point.x, point.y,
                                        {.priority = 24, .x = command.offset_x_mm, .y = command.offset_y_mm,
                                         .rotation_degrees = command.rotation_degrees, .max_scale = max_scale,
                                         .world_units_per_pixel = point.world_units_per_pixel});
            if (emitted) output.layers[24].back().soundingUnit = unit;
            drawn_symbol |= emitted;
        } else if (!command.text.empty()) {
            drawn |= label(output, point, command, max_scale);
        }
    }
    if (!drawn_symbol && virtual_aid_type(point)) {
        Placement placement{.max_scale = max_scale, .world_units_per_pixel = point.world_units_per_pixel};
        rules.point(point, "VirtualAISAidToNavigation", std::nullopt, 1, 0,
            [&](std::string_view list) {
                instructions(list, placement, max_scale, [&](auto symbol, const auto& options) {
                    drawn_symbol |= output.emit(symbol, point.x, point.y, options);
                }, [](auto, auto) {});
            }, [](auto, auto, auto, auto) {});
    }
    drawn |= drawn_symbol;
    if (chart1 && !has_info_symbol && (!get(point, "INFORM").empty() || !get(point, "NINFOM").empty() ||
                                      !get(point, "TXTDSC").empty())) {
        drawn |= output.emit("INFORM01", point.x, point.y,
                             {.priority = 24, .max_scale = max_scale,
                              .world_units_per_pixel = point.world_units_per_pixel});
    }
    if (!drawn && unit == SoundingUnit::any) {
        drawn = output.emit("NEWOBJ01", point.x, point.y,
                            {.priority = 24, .max_scale = max_scale,
                             .world_units_per_pixel = point.world_units_per_pixel});
    }
    // One source feature can supply a stack of labels such as a bridge's open
    // and closed clearances. Keep these rows together during decluttering.
    const bool feature_name = !chart1 && !get(point, "ENC_PLACE_NAME").empty();
    const auto feature_class = get(point, "ENC_PLACE_CLASS");
    const bool bridge_clearance = !chart1 && inland && !feature_name && feature_class == "BRIDGE";
    const auto order = chart1 ? LabelOrder::demonstration : feature_name ? feature_name_order(feature_class) :
        bridge_clearance ? LabelOrder::navigation : LabelOrder::other;
    for (auto i = first; i < output.layers[text_layer].size(); ++i) {
        output.layers[text_layer][i].soundingUnit = unit;
    }
    if (!chart1 || unit == SoundingUnit::any || unit == SoundingUnit::metres) {
        const bool bottom = feature_class == "SBDARE" && !get(point, "PORTRAYAL_OSEA").empty();
        // Give named anchorages first choice of space among routeing labels.
        const float rank = feature_name && feature_class == "ACHARE" ? -1.0F : 0.0F;
        output.label_footprint(text_layer, first, order, rank, feature_name || bridge_clearance || bottom);
    }
    output.stats.mapped_points += drawn ? 1U : 0U;
}

std::vector<std::string> recommended_track_area(const EncPoint& feature, bool plain_boundaries) {
    std::vector<std::string> commands{
        plain_boundaries ? "SimpleLineStyle:dash,0.32,CHGRD;LineInstruction:_simple_" :
                           "LineInstruction:NAVARE51"};
    const auto orientation = number<double>(get(feature, "ORIENT"));
    const auto traffic = number<int>(get(feature, "TRAFIC")).value_or(0);
    if (!orientation || *orientation < 0 || *orientation > 360 || traffic < 1 || traffic > 4) {
        commands.emplace_back("PointInstruction:RECDEF51");
        return commands;
    }

    const bool fixed_marks = number<int>(get(feature, "CATTRK")) == 1;
    const auto* glyph = traffic == 4 ? (fixed_marks ? "RECTRC56" : "RECTRC55") :
                                      (fixed_marks ? "RECTRC58" : "RECTRC57");
    commands.emplace_back("Rotation:PortrayalCRS," + std::to_string(*orientation) +
                          ";PointInstruction:" + glyph);
    auto degrees = std::to_string(std::lround(*orientation));
    degrees.insert(0, 3 - degrees.size(), '0');
    commands.emplace_back("LocalOffset:14.04,0;FontSize:10;TextAlignHorizontal:Start;FontColor:CHBLK");
    commands.emplace_back("TextInstruction:" + degrees + " deg");
    return commands;
}

} // namespace point_detail

} // namespace chart
