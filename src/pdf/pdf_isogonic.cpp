/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "pdf/pdf_isogonic.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <memory>
#include <numbers>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace chart {
namespace {

struct Point {
    double x, y;
    bool operator==(const Point&) const = default;
};

struct Rect {
    double left, top, right, bottom;

    bool contains(const Rect& other) const {
        return left <= other.left && top <= other.top && right >= other.right && bottom >= other.bottom;
    }

    bool overlaps(const Rect& other) const {
        return left < other.right && top < other.bottom && right > other.left && bottom > other.top;
    }
};

using Curve = std::vector<Point>;

Point interpolate(Point start, Point end, double fraction) {
    return {std::lerp(start.x, end.x, fraction), std::lerp(start.y, end.y, fraction)};
}

std::string_view encoded_attribute(const FeatureInfo& feature, std::string_view code) {
    // FeatureInfo stores the value after either "CODE: " or "Name (CODE): ".
    std::string_view attributes(feature.attributes);
    while (!attributes.empty()) {
        const auto newline = attributes.find('\n');
        const auto line = attributes.substr(0, newline);
        const auto colon = line.find(": ");
        if (colon != line.npos) {
            const auto key = line.substr(0, colon);
            const auto code_start = key.rfind('(');
            if (key == code || (code_start != key.npos && key.ends_with(')') &&
                                key.substr(code_start + 1, key.size() - code_start - 2) == code)) {
                return line.substr(colon + 2);
            }
        }
        if (newline == attributes.npos) break;
        attributes.remove_prefix(newline + 1);
    }
    return {};
}

template <class Value>
std::optional<Value> number(std::string_view value) {
    if (value.empty()) return std::nullopt;
    Value result{};
    const auto [last, error] = std::from_chars(value.data(), value.data() + value.size(), result);
    if (error != std::errc{} || last != value.data() + value.size() || !std::isfinite(result)) {
        return std::nullopt;
    }
    return result;
}

std::string east_or_west(double value) {
    return value < 0 ? "W" : value > 0 ? "E" : "";
}

std::string contour_label(double degrees, std::optional<double> change, std::optional<int> year) {
    const auto minutes = std::lround(60 * std::abs(degrees));
    std::string label = std::to_string(minutes / 60) + "°";
    if (minutes % 60) label += std::to_string(minutes % 60) + "′";
    if (minutes != 0) label += east_or_west(degrees);
    if (change) {
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::setprecision(8) << std::abs(*change);
        label += " (" + out.str() + "′" + east_or_west(*change) + ")";
    }
    if (year) label += " [" + std::to_string(*year) + "]";
    return label;
}

std::optional<std::array<Point, 2>> clip_segment(Point start, Point end, const Rect& frame) {
    const double dx = end.x - start.x, dy = end.y - start.y;
    if (!std::isfinite(dx) || !std::isfinite(dy) || (dx == 0 && dy == 0)) {
        return std::nullopt;
    }
    double entry = 0, exit = 1;
    const auto trim = [&](double direction, double space) {
        if (direction < 0) entry = std::max(entry, space / direction);
        else if (direction > 0) exit = std::min(exit, space / direction);
        else if (space < 0) return false;
        return entry < exit;
    };
    if (!trim(-dx, start.x - frame.left) || !trim(dx, frame.right - start.x) ||
        !trim(-dy, start.y - frame.top) || !trim(dy, frame.bottom - start.y)) {
        return std::nullopt;
    }
    return std::array{interpolate(start, end, entry), interpolate(start, end, exit)};
}

struct Annotation {
    Point position;
    double angle;
    Rect bounds;
    std::string text;
};

class IsogonicDrawing {
public:
    IsogonicDrawing(cairo_t* context, Rect frame) : context_(context), frame_(frame) {
        cairo_save(context_);
        cairo_rectangle(context_, frame.left, frame.top, frame.right - frame.left, frame.bottom - frame.top);
        cairo_clip(context_);
        cairo_set_line_width(context_, 0.7);
        cairo_select_font_face(context_, "DejaVu Sans", CAIRO_FONT_SLANT_NORMAL, CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(context_, 8);
        ink();
    }

    IsogonicDrawing(const IsogonicDrawing&) = delete;
    IsogonicDrawing& operator=(const IsogonicDrawing&) = delete;

    ~IsogonicDrawing() { cairo_restore(context_); }

    void curve(std::span<const Point> path, const std::string& text) {
        Curve run;
        for (std::size_t i = 1; i < path.size(); ++i) {
            const auto segment = clip_segment(path[i - 1], path[i], frame_);
            if (!segment || (!run.empty() && run.back() != (*segment)[0])) {
                draw_run(run, text);
                run.clear();
            }
            if (segment) {
                if (run.empty()) run.push_back((*segment)[0]);
                run.push_back((*segment)[1]);
            }
        }
        draw_run(run, text);
    }

    void finish() {
        for (const auto& annotation : annotations_) {
            cairo_save(context_);
            cairo_translate(context_, annotation.position.x, annotation.position.y);
            cairo_rotate(context_, annotation.angle);
            cairo_move_to(context_, 0, 0);
            cairo_text_path(context_, annotation.text.c_str());
            cairo_set_source_rgb(context_, 1, 1, 1);
            cairo_set_line_join(context_, CAIRO_LINE_JOIN_ROUND);
            cairo_set_line_width(context_, 0.85);
            cairo_stroke(context_);
            ink();
            cairo_move_to(context_, 0, 0);
            cairo_show_text(context_, annotation.text.c_str());
            cairo_restore(context_);
        }
        cairo_new_path(context_);
    }

private:
    void ink() {
        cairo_set_source_rgb(context_, 0.55, 0.13, 0.45);
    }

    void draw_run(const Curve& path, const std::string& text) {
        if (path.size() < 2) return;
        cairo_move_to(context_, path.front().x, path.front().y);
        std::vector<double> distance(path.size(), 0);
        for (std::size_t i = 1; i < path.size(); ++i) {
            cairo_line_to(context_, path[i].x, path[i].y);
            distance[i] = distance[i - 1] + std::hypot(path[i].x - path[i - 1].x, path[i].y - path[i - 1].y);
        }
        cairo_stroke(context_);

        cairo_text_extents_t extents{};
        cairo_text_extents(context_, text.c_str(), &extents);
        if (distance.back() < extents.width * 0.75) return;

        const auto sample = [&](double at) {
            const auto index = static_cast<std::size_t>(std::lower_bound(distance.begin(), distance.end(), at) -
                                                        distance.begin());
            if (index == 0) return path.front();
            const double part = distance[index] - distance[index - 1];
            return interpolate(path[index - 1], path[index], part == 0 ? 0 : (at - distance[index - 1]) / part);
        };
        // Align to the visible curve near the placement point, with labels upright.
        constexpr double repeat = 160;
        const double length = distance.back();
        const int count = std::max(1, static_cast<int>(std::floor(length / repeat)));
        for (int i = 0; i < count; ++i) {
            const double center = length * (i + 0.5) / count;
            const double half = std::min(extents.width * 0.25, length / 2);
            const auto before = sample(std::max(0.0, center - half));
            const auto after = sample(std::min(length, center + half));
            const auto angle = std::remainder(std::atan2(after.y - before.y, after.x - before.x), std::numbers::pi);
            const auto position = sample(center);
            add_label(position, angle, extents, text);
        }
    }

    void add_label(Point point, double angle, const cairo_text_extents_t& extents, const std::string& text) {
        const double sine = std::sin(angle), cosine = std::cos(angle);
        const auto rotate = [&](Point offset) {
            return Point{point.x + cosine * offset.x - sine * offset.y,
                         point.y + sine * offset.x + cosine * offset.y};
        };
        constexpr double clearance = 3;
        const double half_width = extents.width / 2 + 1;
        const double top = -clearance + extents.y_bearing - 1;
        const double bottom = -clearance + extents.y_bearing + extents.height + 1;
        const auto corner = rotate({-half_width, top});
        Rect bounds{corner.x, corner.y, corner.x, corner.y};
        for (auto offset : std::array{Point{half_width, top}, Point{half_width, bottom}, Point{-half_width, bottom}}) {
            const auto p = rotate(offset);
            bounds.left = std::min(bounds.left, p.x);
            bounds.top = std::min(bounds.top, p.y);
            bounds.right = std::max(bounds.right, p.x);
            bounds.bottom = std::max(bounds.bottom, p.y);
        }
        if (frame_.contains(bounds) && std::ranges::none_of(annotations_, [&](const auto& prior) {
                return prior.bounds.overlaps(bounds);
            })) {
            annotations_.push_back({rotate({-extents.x_bearing - extents.width / 2, -clearance}), angle, bounds, text});
        }
    }

    cairo_t* context_;
    Rect frame_;
    std::vector<Annotation> annotations_;
};

void draw_geometry(IsogonicDrawing& drawing, const OGRGeometry& geometry,
                   double scale, double origin_x, double origin_y, const std::string& label) {
    const auto shape = wkbFlatten(geometry.getGeometryType());
    if (shape == wkbLineString) {
        const auto& line = *geometry.toLineString();
        Curve path;
        path.reserve(line.getNumPoints());
        for (int i = 0; i < line.getNumPoints(); ++i) {
            path.push_back({origin_x + line.getX(i) * scale, origin_y - line.getY(i) * scale});
        }
        drawing.curve(path, label);
    } else if (shape == wkbMultiLineString || shape == wkbGeometryCollection) {
        for (const auto* part : *geometry.toGeometryCollection()) {
            draw_geometry(drawing, *part, scale, origin_x, origin_y, label);
        }
    }
}

} // namespace

void draw_pdf_isogonics(cairo_t* context, std::span<const FeatureInfo> features,
                       double points_per_metre, double page_origin_x, double page_origin_y,
                       double clip_x, double clip_y, double clip_width, double clip_height) {
    IsogonicDrawing drawing(context, {clip_x, clip_y, clip_x + clip_width, clip_y + clip_height});
    const double scale_denominator = 72.0 / (0.0254 * points_per_metre);
    for (const auto& feature : features) {
        if (feature.acronym != "MAGVAR" || feature.dimension != 1 || feature.geometry.empty() ||
            (feature.max_scale > 0 && scale_denominator > feature.max_scale)) {
            continue;
        }
        const auto degrees = number<double>(encoded_attribute(feature, "VALMAG"));
        if (!degrees || std::abs(*degrees) > 180) continue;
        const auto change = number<double>(encoded_attribute(feature, "VALACM"));
        const auto epoch = encoded_attribute(feature, "RYRMGV");
        const auto year = epoch.size() == 4 ? number<int>(epoch) : std::nullopt;
        OGRGeometry* shape = nullptr;
        const auto error = OGRGeometryFactory::createFromWkb(feature.geometry.data(), nullptr, &shape,
                                                           feature.geometry.size());
        const std::unique_ptr<OGRGeometry, decltype(&OGRGeometryFactory::destroyGeometry)> geometry(
            shape, OGRGeometryFactory::destroyGeometry);
        if (error == OGRERR_NONE && geometry) {
            draw_geometry(drawing, *geometry, points_per_metre, page_origin_x, page_origin_y,
                          contour_label(*degrees, change, year && *year > 0 ? year : std::nullopt));
        }
    }
    drawing.finish();
}

} // namespace chart
