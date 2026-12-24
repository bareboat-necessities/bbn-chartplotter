/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_graticule.hpp"
#include "core/graticule.hpp"
#include "portrayal/chart_projection.hpp"
#include "portrayal/enc.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

namespace chart {
namespace {

// Depths of the frame, outward from the neat line in points.
constexpr double bar_width = 2.6;
constexpr double bar_tick = 3.8;
constexpr double fine_tick = 3.4;
constexpr double line_tick = 5;
constexpr double label_size = 7.2;
constexpr double coordinate_label_gap = 46;

// The scale along one pair of sides.
struct Scale {
    double low; // Graticule angles at the ends.
    double high;
    GraticuleInterval interval;
    std::vector<GraticuleDivision> divisions;
};

struct Grid {
    PdfGraticuleFrame frame;
    double south;
    double north;
    Scale longitude;
    Scale latitude;
    Projection projection;

    double x(double angle) const {
        return frame.origin_x + projection.unwrapped_x(angle / graticuleDegree) * frame.points_per_metre;
    }
    double y(double angle) const {
        return frame.origin_y - projection.y(angle / graticuleDegree) * frame.points_per_metre;
    }
};

void set_ink(cairo_t* context) { cairo_set_source_rgb(context, 0.17, 0.24, 0.29); }

void segment(cairo_t* context, double x0, double y0, double x1, double y1) {
    cairo_move_to(context, x0, y0);
    cairo_line_to(context, x1, y1);
}

Scale make_scale(double low, double high, double points, double points_per_angle) {
    low *= graticuleDegree;
    high *= graticuleDegree;
    // Between two and twelve labels fit along a side.
    const auto interval = graticuleInterval(points_per_angle, points / std::clamp(points / 100.0, 2.0, 12.0));
    return {low, high, interval, graticuleDivisions(low, high, interval)};
}

Grid make_grid(EncOrigin origin, const Projection& projection, PdfGraticuleFrame frame) {
    const auto x = [&](double longitude) {
        return frame.origin_x + projection.unwrapped_x(longitude) * frame.points_per_metre;
    };
    const auto y = [&](double latitude) {
        return frame.origin_y - projection.y(latitude) * frame.points_per_metre;
    };
    // Limit the frame to the projection's domain. This also handles pad added
    // around a chart whose geometry reaches the date-line seam or a polar cap.
    frame.left = std::max(frame.left, x(origin.longitude - 180.0));
    frame.right = std::min(frame.right, x(origin.longitude + 180.0));
    frame.top = std::max(frame.top, y(Projection::maximum_latitude));
    frame.bottom = std::min(frame.bottom, y(-Projection::maximum_latitude));
    const auto longitude = [&](double point) {
        return projection.unwrapped_longitude((point - frame.origin_x) / frame.points_per_metre);
    };
    const auto latitude = [&](double point) {
        return projection.latitude((frame.origin_y - point) / frame.points_per_metre);
    };
    const double west = longitude(frame.left);
    const double east = longitude(frame.right);
    const double south = latitude(frame.bottom);
    const double north = latitude(frame.top);
    // Parallels are closest together where the chart is nearest the equator.
    const double nearest = std::clamp(0.0, south, north);
    const double meridian_points = (x(1.0) - x(0.0)) / graticuleDegree;
    const double parallel_points = meridian_points / std::cos(nearest * Projection::radians_per_degree);
    return {frame, south, north,
        make_scale(west, east, frame.right - frame.left, meridian_points),
        make_scale(south, north, frame.bottom - frame.top, parallel_points), projection};
}

void label(cairo_t* context, const std::string& text, double x, double y, double rotation, double alignment) {
    cairo_save(context);
    cairo_translate(context, x, y);
    cairo_rotate(context, rotation);
    cairo_text_extents_t extents;
    cairo_text_extents(context, text.c_str(), &extents);
    const double left = -extents.x_bearing - extents.width * alignment;
    // A white edge separates the reading from chart names that overhang the frame.
    cairo_move_to(context, left, 0);
    cairo_text_path(context, text.c_str());
    cairo_set_source_rgb(context, 1, 1, 1);
    cairo_set_line_width(context, 2);
    cairo_set_line_join(context, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(context);
    set_ink(context);
    cairo_move_to(context, left, 0);
    cairo_show_text(context, text.c_str());
    cairo_restore(context);
}

void latitude_labels(cairo_t* context, const PdfGraticuleFrame& frame, const std::string& value,
                     double point, double alignment, double outward = 0.0) {
    constexpr double quarter_turn = std::numbers::pi / 2;
    label(context, value, frame.left - 9.0 - outward, point, -quarter_turn, alignment);
    label(context, value, frame.right + 9.0 + outward, point, quarter_turn, 1.0 - alignment);
}

void longitude_labels(cairo_t* context, const PdfGraticuleFrame& frame, const std::string& value,
                      double point, double alignment, double outward = 0.0) {
    label(context, value, point, frame.top - 8.0 - outward, 0, alignment);
    label(context, value, point, frame.bottom + 12.0 + outward, 0, alignment);
}

// Integrate the WGS 84 radius of curvature along a meridian. The scale bar is
// only displayed on large-scale plots, where eight Simpson panels are ample.
double meridian_metres(double south, double north) {
    constexpr double flattening = 1.0 / 298.257223563;
    constexpr double eccentricity_squared = flattening * (2.0 - flattening);
    constexpr int panels = 8;
    const double start = south * Projection::radians_per_degree;
    const double step = (north - south) * Projection::radians_per_degree / panels;
    double sum = 0;
    for (int i = 0; i <= panels; ++i) {
        const double sine = std::sin(start + step * i);
        const double d = 1.0 - eccentricity_squared * sine * sine;
        const int weight = i == 0 || i == panels ? 1 : i % 2 ? 4 : 2;
        sum += weight / (d * std::sqrt(d));
    }
    return Projection::earth_radius * (1.0 - eccentricity_squared) * sum * step / 3;
}

double latitude_at_distance(double south, double north, double distance) {
    double low = south;
    double high = north;
    for (int i = 0; i < 32; ++i) {
        const double mid = std::midpoint(low, high);
        if (meridian_metres(south, mid) < distance) low = mid;
        else high = mid;
    }
    return std::midpoint(low, high);
}

void draw_metric_scale(cairo_t* context, const Grid& grid) {
    constexpr double points_per_metre_at_50000 = 72.0 / (0.0254 * 50000.0);
    const auto& frame = grid.frame;
    const double height = frame.bottom - frame.top;
    if (frame.points_per_metre < points_per_metre_at_50000 || height < 140.0) return;
    const double length = meridian_metres(grid.south, grid.north);
    const double target = length / std::clamp(height / 70.0, 2.0, 12.0);
    if (target < 1.0) return;
    const double order = std::pow(10.0, std::floor(std::log10(target)));
    const double step = (target <= 2 * order ? 2 : target <= 5 * order ? 5 : 10) * order;
    const double x = frame.left - 23.0;
    const auto y = [&](double metres) {
        const double latitude = latitude_at_distance(grid.south, grid.north, metres);
        return grid.y(latitude * graticuleDegree);
    };
    cairo_set_line_width(context, 0.45);
    segment(context, x, frame.top, x, frame.bottom);
    cairo_stroke(context);
    label(context, "0 m", x - 3.0, frame.bottom, -std::numbers::pi / 2, 0.0);
    for (int i = 0; i * step < length; ++i) {
        const double lower = i == 0 ? frame.bottom : y(i * step);
        const double upper = (i + 1) * step >= length ? frame.top : y((i + 1) * step);
        if (i % 2 == 0) {
            cairo_rectangle(context, x, upper, 3.0, lower - upper);
            cairo_fill(context);
        }
        segment(context, x, lower, x + 4.0, lower);
        cairo_stroke(context);
        if (i && lower - frame.top > 12.0) {
            const std::string value = std::to_string(std::llround(i * step));
            label(context, value, x - 3.0, lower, -std::numbers::pi / 2, 0.5);
        }
    }
}

void draw_bars(cairo_t* context, const Grid& grid) {
    const auto& frame = grid.frame;
    for (const auto& [low, high] : graticuleBars(grid.longitude.low, grid.longitude.high, grid.longitude.interval)) {
        const double left = grid.x(low), width = grid.x(high) - left;
        cairo_rectangle(context, left, frame.top - bar_width, width, bar_width);
        cairo_rectangle(context, left, frame.bottom, width, bar_width);
    }
    for (const auto& [low, high] : graticuleBars(grid.latitude.low, grid.latitude.high, grid.latitude.interval)) {
        const double top = grid.y(high), height = grid.y(low) - top;
        cairo_rectangle(context, frame.left - bar_width, top, bar_width, height);
        cairo_rectangle(context, frame.right, top, bar_width, height);
    }
    cairo_fill(context);
}

void draw_ticks(cairo_t* context, const Grid& grid) {
    const auto& frame = grid.frame;
    // A line's tick crosses the bars. The others stand on them.
    const auto reach = [](GraticuleRank rank) {
        return rank == GraticuleRank::line ? std::pair{0.0, line_tick}
             : rank == GraticuleRank::bar ? std::pair{bar_width, bar_tick} : std::pair{bar_width, fine_tick};
    };
    for (const auto& [angle, rank] : grid.longitude.divisions) {
        const auto [inner, outer] = reach(rank);
        const double x = grid.x(static_cast<double>(angle));
        segment(context, x, frame.top - inner, x, frame.top - outer);
        segment(context, x, frame.bottom + inner, x, frame.bottom + outer);
    }
    for (const auto& [angle, rank] : grid.latitude.divisions) {
        const auto [inner, outer] = reach(rank);
        const double y = grid.y(static_cast<double>(angle));
        segment(context, frame.left - inner, y, frame.left - outer, y);
        segment(context, frame.right + inner, y, frame.right + outer, y);
    }
}

void draw_border(cairo_t* context, const Grid& grid) {
    const auto& frame = grid.frame;
    const double width = frame.right - frame.left;
    const double height = frame.bottom - frame.top;
    // Chart names can overhang the frame. Clear the bars' band beneath it.
    cairo_set_source_rgb(context, 1, 1, 1);
    cairo_set_line_width(context, bar_width);
    cairo_rectangle(context, frame.left - bar_width / 2, frame.top - bar_width / 2, width + bar_width, height + bar_width);
    cairo_stroke(context);
    set_ink(context);
    draw_bars(context, grid);
    cairo_set_line_width(context, 0.6);
    cairo_rectangle(context, frame.left, frame.top, width, height);
    cairo_stroke(context);
    cairo_set_line_width(context, 0.4);
    cairo_rectangle(context, frame.left - bar_width, frame.top - bar_width,
                    width + 2 * bar_width, height + 2 * bar_width);
    draw_ticks(context, grid);
    cairo_stroke(context);

    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, label_size);
    // The corners state the exact limits of the chart.
    const auto corner = [](const Scale& scale, double angle, GraticuleAxis axis) {
        return graticuleLabel(angle, axis, std::min(scale.interval.tick, graticuleMinute));
    };
    const auto west = corner(grid.longitude, grid.longitude.low, GraticuleAxis::longitude);
    const auto east = corner(grid.longitude, grid.longitude.high, GraticuleAxis::longitude);
    const auto south = corner(grid.latitude, grid.latitude.low, GraticuleAxis::latitude);
    const auto north = corner(grid.latitude, grid.latitude.high, GraticuleAxis::latitude);
    // On a narrow frame, put the two corner readings on adjacent lines.
    const bool narrow = width < 2 * coordinate_label_gap;
    const bool short_frame = height < 2 * coordinate_label_gap;
    longitude_labels(context, frame, west, frame.left, 0.0);
    longitude_labels(context, frame, east, narrow ? std::max(frame.right, frame.left + coordinate_label_gap) : frame.right,
                     1.0, narrow ? 9.0 : 0.0);
    latitude_labels(context, frame, north, frame.top, 1.0);
    latitude_labels(context, frame, south, short_frame ? std::max(frame.bottom, frame.top + coordinate_label_gap) : frame.bottom,
                    0.0, short_frame ? 9.0 : 0.0);
    double last = frame.left + coordinate_label_gap / 2;
    for (const auto& [value, rank] : grid.longitude.divisions) {
        const auto angle = static_cast<double>(value);
        const double x = grid.x(angle);
        if (rank == GraticuleRank::line && x - last >= coordinate_label_gap &&
            frame.right - x >= 1.5 * coordinate_label_gap) {
            longitude_labels(context, frame, graticuleLabel(angle, GraticuleAxis::longitude, grid.longitude.interval.line),
                             x, 0.5);
            last = x;
        }
    }
    last = frame.bottom - coordinate_label_gap / 2;
    for (const auto& [value, rank] : grid.latitude.divisions) {
        const auto angle = static_cast<double>(value);
        const double y = grid.y(angle);
        if (rank == GraticuleRank::line && last - y >= coordinate_label_gap &&
            y - frame.top >= 1.5 * coordinate_label_gap) {
            latitude_labels(context, frame, graticuleLabel(angle, GraticuleAxis::latitude, grid.latitude.interval.line),
                            y, 0.5);
            last = y;
        }
    }
    draw_metric_scale(context, grid);
}

void draw_grid_lines(cairo_t* context, const Grid& grid) {
    const auto& frame = grid.frame;
    cairo_set_source_rgba(context, 0.36, 0.47, 0.55, 0.52);
    cairo_set_line_width(context, 0.42);
    const std::array dashes{2.0, 2.5};
    cairo_set_dash(context, dashes.data(), dashes.size(), 0.0);
    for (const auto& [angle, rank] : grid.longitude.divisions) {
        const double x = grid.x(static_cast<double>(angle));
        if (rank == GraticuleRank::line) segment(context, x, frame.top, x, frame.bottom);
    }
    for (const auto& [angle, rank] : grid.latitude.divisions) {
        const double y = grid.y(static_cast<double>(angle));
        if (rank == GraticuleRank::line) segment(context, frame.left, y, frame.right, y);
    }
    cairo_stroke(context);
}

} // namespace

void draw_pdf_graticule(cairo_t* context, EncOrigin origin, const PdfGraticuleFrame& frame, bool border) {
    if (!std::isfinite(origin.latitude) || std::abs(origin.latitude) > 90.0 ||
        !std::isfinite(origin.longitude) || std::abs(origin.longitude) > 180.0 ||
        !std::isfinite(frame.points_per_metre) || frame.points_per_metre <= 0.0 ||
        !std::isfinite(frame.origin_x) || !std::isfinite(frame.origin_y) ||
        !std::isfinite(frame.left) || !std::isfinite(frame.top) ||
        !std::isfinite(frame.right) || !std::isfinite(frame.bottom) ||
        frame.right <= frame.left || frame.bottom <= frame.top) {
        return;
    }
    const Projection projection(origin.longitude, origin.latitude);
    const Grid grid = make_grid(origin, projection, frame);
    if (grid.frame.right <= grid.frame.left || grid.frame.bottom <= grid.frame.top) return;
    cairo_save(context);
    if (border) draw_border(context, grid);
    else draw_grid_lines(context, grid);
    cairo_restore(context);
}

} // namespace chart
