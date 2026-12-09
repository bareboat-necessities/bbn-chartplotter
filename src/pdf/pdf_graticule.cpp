/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_graticule.hpp"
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

constexpr double arcseconds_per_degree = 3600;
constexpr double border_tick = 5;
constexpr double label_size = 7.2;
constexpr double coordinate_label_gap = 46;

struct Tick {
    double arcseconds;
    double point;
    bool major;
};

struct Grid {
    PdfGraticuleFrame frame;
    double west;
    double east;
    double south;
    double north;
    double latitude_step;
    double longitude_step;
    std::vector<Tick> meridians;
    std::vector<Tick> parallels;
};

void segment(cairo_t* context, double x0, double y0, double x1, double y1) {
    cairo_move_to(context, x0, y0);
    cairo_line_to(context, x1, y1);
}

double angular_step(double degrees, double points) {
    constexpr std::array steps{0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1.0, 2.0, 5.0, 10.0,
        15.0, 20.0, 30.0, 60.0, 120.0, 180.0, 300.0, 600.0, 900.0, 1200.0, 1800.0,
        3600.0, 7200.0, 10800.0, 18000.0, 36000.0, 54000.0, 72000.0, 108000.0, 162000.0,
        216000.0, 324000.0, 648000.0};
    const auto target = degrees * arcseconds_per_degree / std::clamp(points / 100.0, 2.0, 12.0);
    const auto candidate = std::ranges::lower_bound(steps, target);
    return candidate == steps.end() ? steps.back() : *candidate;
}

template <class ToPoints>
std::vector<Tick> ticks(double lower, double upper, double major_step, double points, ToPoints to_points) {
    constexpr int subdivisions = 5;
    const int multiplier = points >= 130 ? subdivisions : 1;
    const double step = major_step / multiplier;
    const auto first = static_cast<long long>(std::ceil(lower * arcseconds_per_degree / step));
    const auto last = static_cast<long long>(std::floor(upper * arcseconds_per_degree / step));
    std::vector<Tick> result;
    for (auto index = first; index <= last; ++index) {
        const double angle = index * step;
        result.push_back({angle, to_points(angle / arcseconds_per_degree), index % multiplier == 0});
    }
    return result;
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
    const double width = frame.right - frame.left;
    const double height = frame.bottom - frame.top;
    const double lon_step = angular_step(east - west, width);
    const double lat_step = angular_step(north - south, height);
    return {frame, west, east, south, north, lat_step, lon_step,
        ticks(west, east, lon_step, width, x), ticks(south, north, lat_step, height, y)};
}

std::string coordinate(double degrees, bool longitude, double step, bool corner) {
    if (longitude) degrees = std::remainder(degrees, 360.0);
    const int precision = step < 0.1 ? 100 : step < 1 ? 10 : 1;
    const auto angle = std::llround(std::abs(degrees) * arcseconds_per_degree * precision);
    const long long degree = angle / (3600 * precision);
    const long long minute = angle / (60 * precision) % 60;
    const long long second = angle / precision % 60;
    const long long fraction = angle % precision;
    std::string label = std::to_string(degree) + "°";
    if (corner || minute || second || fraction || step < 3600) {
        if (minute < 10) label += '0';
        label += std::to_string(minute) + "′";
    }
    if (corner || second || fraction || step < 60) {
        if (second < 10) label += '0';
        label += std::to_string(second);
        if (precision > 1) {
            label += '.';
            if (precision == 100 && fraction < 10) label += '0';
            label += std::to_string(fraction);
        }
        label += "″";
    }
    if (angle && !(longitude && angle == 180 * 3600 * precision)) {
        label += longitude ? (degrees < 0 ? 'W' : 'E') : (degrees < 0 ? 'S' : 'N');
    }
    return label;
}

void label(cairo_t* context, const std::string& text, double x, double y, double rotation, double alignment) {
    cairo_save(context);
    cairo_translate(context, x, y);
    cairo_rotate(context, rotation);
    cairo_text_extents_t extents;
    cairo_text_extents(context, text.c_str(), &extents);
    cairo_move_to(context, -extents.x_bearing - extents.width * alignment, 0);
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

void draw_metric_scale(cairo_t* context, const Grid& grid, const Projection& projection) {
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
        return frame.origin_y - projection.y(latitude) * frame.points_per_metre;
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

void draw_border(cairo_t* context, const Grid& grid, const Projection& projection) {
    const auto& frame = grid.frame;
    const double width = frame.right - frame.left;
    const double height = frame.bottom - frame.top;
    cairo_set_source_rgb(context, 0.17, 0.24, 0.29);
    cairo_set_line_width(context, 0.6);
    cairo_rectangle(context, frame.left, frame.top, width, height);
    cairo_stroke(context);
    for (const auto& tick : grid.meridians) {
        const double length = tick.major ? border_tick : border_tick * 0.5;
        segment(context, tick.point, frame.top, tick.point, frame.top - length);
        segment(context, tick.point, frame.bottom, tick.point, frame.bottom + length);
    }
    for (const auto& tick : grid.parallels) {
        const double length = tick.major ? border_tick : border_tick * 0.5;
        segment(context, frame.left, tick.point, frame.left - length, tick.point);
        segment(context, frame.right, tick.point, frame.right + length, tick.point);
    }
    cairo_stroke(context);

    cairo_select_font_face(context, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(context, label_size);
    // On a narrow frame, put the two corner readings on adjacent lines.
    const bool narrow = width < 2 * coordinate_label_gap;
    const bool short_frame = height < 2 * coordinate_label_gap;
    longitude_labels(context, frame, coordinate(grid.west, true, grid.longitude_step, true), frame.left, 0.0);
    longitude_labels(context, frame, coordinate(grid.east, true, grid.longitude_step, true),
                     narrow ? std::max(frame.right, frame.left + coordinate_label_gap) : frame.right,
                     1.0, narrow ? 9.0 : 0.0);
    latitude_labels(context, frame, coordinate(grid.north, false, grid.latitude_step, true), frame.top, 1.0);
    latitude_labels(context, frame, coordinate(grid.south, false, grid.latitude_step, true),
                    short_frame ? std::max(frame.bottom, frame.top + coordinate_label_gap) : frame.bottom,
                    0.0, short_frame ? 9.0 : 0.0);
    double last = frame.left + coordinate_label_gap / 2;
    for (const auto& tick : grid.meridians) {
        if (tick.major && tick.point - last >= coordinate_label_gap &&
            frame.right - tick.point >= 1.5 * coordinate_label_gap) {
            const double degrees = tick.arcseconds / arcseconds_per_degree;
            longitude_labels(context, frame, coordinate(degrees, true, grid.longitude_step, false), tick.point, 0.5);
            last = tick.point;
        }
    }
    last = frame.bottom - coordinate_label_gap / 2;
    for (const auto& tick : grid.parallels) {
        if (tick.major && last - tick.point >= coordinate_label_gap &&
            tick.point - frame.top >= 1.5 * coordinate_label_gap) {
            const double degrees = tick.arcseconds / arcseconds_per_degree;
            latitude_labels(context, frame, coordinate(degrees, false, grid.latitude_step, false), tick.point, 0.5);
            last = tick.point;
        }
    }
    draw_metric_scale(context, grid, projection);
}

void draw_grid_lines(cairo_t* context, const Grid& grid) {
    const auto& frame = grid.frame;
    cairo_set_source_rgba(context, 0.36, 0.47, 0.55, 0.52);
    cairo_set_line_width(context, 0.42);
    const std::array dashes{2.0, 2.5};
    cairo_set_dash(context, dashes.data(), dashes.size(), 0.0);
    for (const auto& tick : grid.meridians) {
        if (tick.major) segment(context, tick.point, frame.top, tick.point, frame.bottom);
    }
    for (const auto& tick : grid.parallels) {
        if (tick.major) segment(context, frame.left, tick.point, frame.right, tick.point);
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
    if (border) draw_border(context, grid, projection);
    else draw_grid_lines(context, grid);
    cairo_restore(context);
}

} // namespace chart
