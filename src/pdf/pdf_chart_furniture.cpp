/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_chart_furniture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <locale>
#include <numbers>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace chart {
namespace {

constexpr double degree = std::numbers::pi / 180;
constexpr double rose_radius = 86;

void ink(cairo_t* context) {
    cairo_set_source_rgb(context, 0.12, 0.17, 0.21);
}

void magnetic_ink(cairo_t* context) {
    cairo_set_source_rgb(context, 0.55, 0.13, 0.45);
}

void line(cairo_t* context, double x1, double y1, double x2, double y2) {
    cairo_move_to(context, x1, y1);
    cairo_line_to(context, x2, y2);
}

void text(cairo_t* context, std::string_view value, double x, double y, double size,
          double width, bool centered = false, bool bold = false) {
    const std::string content(value);
    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, size);
    cairo_text_extents_t extents{};
    cairo_text_extents(context, content.c_str(), &extents);
    if (extents.width > width) {
        cairo_set_font_size(context, size * width / extents.width);
        cairo_text_extents(context, content.c_str(), &extents);
    }
    cairo_move_to(context, x - extents.x_bearing - (centered ? extents.width / 2 : 0), y);
    cairo_show_text(context, content.c_str());
    cairo_new_path(context);
}

std::string number(double value, int precision = 0) {
    std::ostringstream stream;
    stream.imbue(std::locale::classic());
    stream << std::fixed << std::setprecision(precision) << value;
    return std::move(stream).str();
}

std::string direction(double east) {
    if (east == 0) return {};
    return east > 0 ? " E" : " W";
}

std::string variation_label(const MagneticVariation& variation) {
    const long minutes = std::lround(std::abs(variation.degrees_east) * 60);
    std::string label = "VAR " + std::to_string(minutes / 60) + "°";
    if (minutes % 60 != 0) {
        label += std::to_string(minutes % 60) + "′";
    }
    label += direction(minutes == 0 ? 0 : variation.degrees_east);
    if (variation.reference_year) {
        label += " (" + std::to_string(*variation.reference_year) + ")";
    }
    return label;
}

void ring(cairo_t* context, double x, double y, double radius, double offset, bool is_magnetic) {
    cairo_set_line_width(context, 0.65);
    cairo_arc(context, x, y, radius, 0, 2 * std::numbers::pi);
    cairo_stroke(context);
    for (int bearing = 0; bearing < 360; ++bearing) {
        const double angle = (bearing + offset) * degree;
        const double sine = std::sin(angle);
        const double cosine = std::cos(angle);
        const double tick = bearing % 10 == 0 ? 7 : bearing % 5 == 0 ? 4.4 : 2.5;
        line(context, x + sine * radius, y - cosine * radius,
             x + sine * (radius - tick), y - cosine * (radius - tick));
        if (!is_magnetic && bearing % 90 == 0) {
            line(context, x + sine * radius, y - cosine * radius,
                 x + sine * (radius + 7), y - cosine * (radius + 7));
        }
    }
    cairo_stroke(context);
    for (int bearing = 0; bearing < 360; bearing += 10) {
        const double angle = (bearing + offset) * degree;
        const double position = radius - 13;
        const auto label = std::to_string(bearing) + (bearing == 0 ? "°" : "");
        text(context, label, x + std::sin(angle) * position, y - std::cos(angle) * position + 2,
             is_magnetic ? 4.0 : 6.2, 20, true);
    }
}

void north_star(cairo_t* context, double x, double y) {
    for (int point = 0; point < 16; ++point) {
        const double angle = point * std::numbers::pi / 8;
        const double length = point % 4 == 0 ? 8.0 : point % 2 == 0 ? 5.0 : 2.2;
        const double px = x + std::sin(angle) * length;
        const double py = y - std::cos(angle) * length;
        if (point == 0) cairo_move_to(context, px, py);
        else cairo_line_to(context, px, py);
    }
    cairo_close_path(context);
    cairo_fill(context);
}

void compass(cairo_t* context, double x, double y, const MagneticVariation* variation) {
    magnetic_ink(context);
    ring(context, x, y, rose_radius, 0, false);
    north_star(context, x, y - rose_radius - 8);
    if (variation) {
        ring(context, x, y, 61, variation->degrees_east, true);
        cairo_save(context);
        cairo_translate(context, x, y);
        cairo_rotate(context, variation->degrees_east * degree);
        line(context, 0, -61, 0, -72);
        line(context, -3, -67, 0, -72);
        line(context, 3, -67, 0, -72);
        cairo_stroke(context);
        cairo_restore(context);
        text(context, "MAGNETIC", x, y - 17, 6, 70, true);
        text(context, variation_label(*variation), x, y - 1, 8.5, 81, true, true);
        if (variation->annual_minutes_east) {
            const double change = *variation->annual_minutes_east;
            const auto precision = change == std::round(change) ? 0 : 1;
            text(context, "Annual change", x, y + 12, 6, 70, true);
            text(context, number(std::abs(change), precision) + "′" + direction(change),
                 x, y + 23, 7, 70, true);
        }
    } else {
        text(context, "TRUE", x, y + 3, 9, 70, true, true);
    }
    ink(context);
}

void field(cairo_t* context, std::string_view label, std::string_view value, double x, double y,
           double width) {
    text(context, label, x, y, 8, width, false, true);
    text(context, value.empty() ? "Unavailable in source" : value, x, y + 15, 10, width);
}

std::string shared_datum(std::span<const ChartFurnitureData> cells,
                         std::string ChartFurnitureData::* member) {
    const auto& value = cells.front().*member;
    if (std::ranges::all_of(cells, [&](const auto& cell) { return cell.*member == value; })) {
        return value;
    }
    return "Varies by source cell";
}

const MagneticVariation* unique_variation(const std::vector<const MagneticVariation*>& records) {
    if (records.empty()) return nullptr;
    const auto* first = records.front();
    const auto same_record = [first](const MagneticVariation* record) {
        return *record == *first;
    };
    return std::ranges::all_of(records, same_record) ? first : nullptr;
}

const MagneticVariation* nearest_variation(const std::vector<const MagneticVariation*>& points, EncOrigin location) {
    std::vector<const MagneticVariation*> nearest;
    double minimum = 2;
    constexpr double tolerance = 1e-14;
    for (const auto* record : points) {
        const auto position = *record->position;
        const auto latitude = std::sin((position.latitude - location.latitude) * degree / 2);
        const auto longitude = std::sin((position.longitude - location.longitude) * degree / 2);
        const auto distance = latitude * latitude + longitude * longitude *
            std::cos(position.latitude * degree) * std::cos(location.latitude * degree);
        if (distance < minimum - tolerance) {
            nearest.clear();
            minimum = distance;
        }
        if (std::abs(distance - minimum) <= tolerance) {
            nearest.push_back(record);
        }
    }
    return unique_variation(nearest);
}

void depth_conversion(cairo_t* context, double x, double y, double width) {
    text(context, "Depth conversion", x, y, 8, width, false, true);
    constexpr std::array<std::pair<std::string_view, double>, 3> units{{
        {"m", 1}, {"ft", 0.3048}, {"fm", 1.8288}
    }};
    for (std::size_t row = 0; row < units.size(); ++row) {
        const auto [label, metres] = units[row];
        const auto baseline = y + 16 + 12 * row;
        text(context, label, x, baseline, 8, 16);
        for (int i = 0; i <= 4; ++i) {
            text(context, number(i * 5 / metres, row == 0 ? 0 : 1),
                 x + 40 + i * 39, baseline, 8, 36, true);
        }
    }
}

void scale_bar(cairo_t* context, double x, double y, double points_per_metre) {
    const double target = 136 / points_per_metre;
    const double magnitude = std::pow(10.0, std::floor(std::log10(target)));
    const double ratio = target / magnitude;
    const double length = (ratio >= 5 ? 5 : ratio >= 2 ? 2 : 1) * magnitude;
    const double width = length * points_per_metre;
    cairo_set_line_width(context, 0.6);
    cairo_rectangle(context, x, y, width, 5);
    cairo_stroke(context);
    cairo_rectangle(context, x, y, width / 2, 5);
    cairo_fill(context);
    const auto length_label = length >= 1000 ? number(length / 1000) + " km"
        : number(length, length < 1 ? static_cast<int>(-std::floor(std::log10(length))) : 0) + " m";
    text(context, "0", x, y - 4, 7, 20, true);
    text(context, length_label, x + width, y - 4, 7, 70, true);
}

void arrow(cairo_t* context, double x, double top, double bottom) {
    line(context, x, top, x, bottom);
    line(context, x - 3, top + 5, x, top);
    line(context, x + 3, top + 5, x, top);
    line(context, x - 3, bottom - 5, x, bottom);
    line(context, x + 3, bottom - 5, x, bottom);
    cairo_stroke(context);
}

void tidal_datum_diagram(cairo_t* context, double x, double y) {
    cairo_save(context);
    cairo_translate(context, x, y);
    // This educational cross-section uses arbitrary vertical spacing.
    cairo_set_source_rgb(context, 0.82, 0.94, 0.99);
    cairo_rectangle(context, 16, 162, 540, 237);
    cairo_fill(context);

    cairo_set_source_rgb(context, 0.84, 0.76, 0.55);
    cairo_move_to(context, 16, 372);
    cairo_curve_to(context, 125, 377, 150, 390, 247, 358);
    cairo_curve_to(context, 278, 348, 311, 355, 348, 307);
    cairo_curve_to(context, 375, 266, 385, 249, 410, 285);
    cairo_curve_to(context, 432, 334, 450, 320, 465, 262);
    cairo_curve_to(context, 489, 169, 507, 137, 556, 130);
    cairo_line_to(context, 556, 399);
    cairo_line_to(context, 16, 399);
    cairo_close_path(context);
    cairo_fill(context);

    ink(context);
    cairo_set_line_width(context, 0.7);
    for (const auto& [level, label] : std::array<std::pair<double, std::string_view>, 5>{{
             {110, "MHHW"}, {133, "MHW"}, {200, "MSL"}, {236, "MLW"}, {302, "MLLW (chart datum)"},
         }}) {
        const double dashes[]{3, 3};
        if (level != 302) cairo_set_dash(context, dashes, 2, 0);
        line(context, 16, level, level < 162 ? 490 : 452, level);
        cairo_stroke(context);
        cairo_set_dash(context, nullptr, 0, 0);
        text(context, label, 20, level - 5, 8, 110, false, level == 302);
    }
    cairo_set_source_rgb(context, 0.1, 0.42, 0.61);
    line(context, 16, 162, 490, 162);
    cairo_stroke(context);
    text(context, "Water surface at time of observation", 273, 155, 8, 199);
    ink(context);

    // A bridge clearance is referenced to high water in this example.
    cairo_rectangle(context, 60, 65, 213, 5);
    cairo_fill(context);
    line(context, 60, 70, 60, 199);
    line(context, 273, 70, 273, 199);
    cairo_stroke(context);
    magnetic_ink(context);
    arrow(context, 135, 72, 132);
    text(context, "Charted clearance", 143, 89, 8, 111);
    ink(context);

    arrow(context, 124, 162, 302);
    text(context, "Height of tide", 130, 223, 8, 100);
    arrow(context, 299, 162, 348);
    text(context, "Observed depth", 305, 219, 8, 110);
    arrow(context, 198, 302, 371);
    text(context, "Charted depth", 204, 328, 8, 90);
    arrow(context, 396, 269, 302);
    text(context, "Drying height", 401, 283, 8, 92);

    cairo_rectangle(context, 533, 82, 8, 56);
    cairo_stroke(context);
    line(context, 531, 85, 537, 78);
    line(context, 537, 78, 543, 85);
    cairo_stroke(context);
    line(context, 490, 133, 556, 133);
    cairo_stroke(context);
    arrow(context, 519, 87, 133);
    text(context, "Light elevation", 448, 101, 8, 67);
    text(context, "Planes and separation vary by chart", 16, 419, 8, 510);
    cairo_restore(context);
}

} // namespace

void draw_pdf_chart_furniture(cairo_t* context, double chart_width, double points_per_metre,
                              std::string_view title, std::span<const ChartFurnitureData> cells,
                              std::optional<EncOrigin> magnetic_point) {
    const double x = chart_width + pdf_furniture_margin;
    const double width = pdf_furniture_sidebar_width - 2 * pdf_furniture_margin;
    const double center = x + width / 2;
    ink(context);
    const auto heading = cells.size() == 1 && !cells.front().cell_name.empty()
        ? std::string_view(cells.front().cell_name) : title;
    text(context, heading, x, 34, 18, width, false, true);

    std::vector<const MagneticVariation*> records;
    std::vector<const MagneticVariation*> points;
    for (const auto& cell : cells) {
        for (const auto& candidate : cell.magnetic_variations) {
            records.push_back(&candidate);
            if (candidate.position) points.push_back(&candidate);
        }
    }
    // A point rose describes the labeled location. Use a regional value only
    // when there are no points and the source supplies one unambiguous record.
    const auto* variation = magnetic_point ? nearest_variation(points, *magnetic_point) : unique_variation(points);
    if (!magnetic_point && points.empty() && records.size() == 1) {
        variation = records.front();
    }
    compass(context, center, 147, variation);
    if (!variation) {
        const char* status = "Multiple magnetic variation records";
        if (records.empty()) status = "Magnetic variation unavailable";
        else if (magnetic_point) status = "No unique encoded magnetic point";
        text(context, status, center, 249, 8, width, true);
    } else if (!variation->location.empty()) {
        text(context, variation->location, center, 249, 8, width, true);
    }

    field(context, "Horizontal datum (positions)", shared_datum(cells, &ChartFurnitureData::horizontal_datum),
          x, 277, width);
    field(context, "Sounding datum (depths)", shared_datum(cells, &ChartFurnitureData::sounding_datum),
          x, 312, width);
    field(context, "Height datum (elevations)", shared_datum(cells, &ChartFurnitureData::height_datum),
          x, 347, width);
    if (cells.size() == 1) {
        const auto& cell = cells.front();
        auto edition = cell.edition;
        if (!cell.update_number.empty()) {
            if (!edition.empty()) edition += "  ·  ";
            edition += "Update " + cell.update_number;
        }
        if (!cell.issue_date.empty()) {
            if (!edition.empty()) edition += "  ·  ";
            edition += cell.issue_date;
        }
        field(context, "ENC edition / issue", edition, x, 382, width);
        if (cell.compilation_scale) {
            text(context, "Compilation scale 1:" + std::to_string(*cell.compilation_scale),
                 x, 422, 8, width);
        }
    } else {
        text(context, std::to_string(cells.size()) + " source cells", x, 382, 8, width);
    }
    const double print_scale = 72.0 / (0.0254 * points_per_metre);
    text(context, "Print scale 1:" + number(print_scale, print_scale < 1 ? 2 : 0), x, 448, 8, width);
    scale_bar(context, x + 12, 470, points_per_metre);
    text(context, "Scale at projection origin", x, 489, 7, width);
    text(context, "Depths shown in metres", x, 514, 8, width);
    depth_conversion(context, x, 547, width);
    text(context, "Experimental chart export", x, 625, 8, width, false, true);
}

void draw_pdf_furniture_reference(cairo_t* context) {
    ink(context);
    text(context, "Compass rose and chart datums", 30, 45, 25, 900, false, true);
    text(context, "U.S. Chart No. 1  /  A, B70 and H20", 31, 70, 11, 900);
    cairo_set_line_width(context, 0.75);
    line(context, 30, 89, 948, 89);
    line(context, 346, 106, 346, 524);
    cairo_stroke(context);

    text(context, "A / B70   Compass and marginal notes", 31, 121, 13, 301, false, true);
    const MagneticVariation example{-4.25, 2018, 8, {}, std::nullopt};
    compass(context, 172, 236, &example);
    text(context, "Outer ring true  ·  Inner ring magnetic", 172, 340, 8, 275, true);
    field(context, "Horizontal datum (positions)", "WGS 84", 31, 379, 287);
    field(context, "Sounding datum (depths)", "Mean Lower Low Water (MLLW)", 31, 418, 287);
    field(context, "Height datum (elevations)", "Mean High Water (MHW)", 31, 457, 287);
    text(context, "Example values", 31, 506, 8, 287);

    text(context, "H20   Tidal levels and charted measurements", 371, 121, 13, 566, false, true);
    tidal_datum_diagram(context, 382, 101);
    text(context, "Reference schematic  ·  Vertical spacing is illustrative", 31, 545, 8, 900);
}

} // namespace chart
