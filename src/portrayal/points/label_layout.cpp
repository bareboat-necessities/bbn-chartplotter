/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

float pixel_scale(const LabelFootprint& label, float scale_denominator) {
    const float screen_scale = scale_denominator * metresPerDisplayPixel;
    if (label.world_units_per_pixel > 0.0F) {
        return label.world_units_per_pixel;
    }
    return label.world_units_per_pixel < 0.0F
        ? std::min(-label.world_units_per_pixel, screen_scale) : screen_scale;
}

ChartBounds label_bounds(const LabelFootprint& label, float scale_denominator) {
    const auto scale = pixel_scale(label, scale_denominator);
    return {label.x + (label.pixels.min_x - label_gap) * scale,
            label.y - (label.pixels.max_y + label_gap) * scale,
            label.x + (label.pixels.max_x + label_gap) * scale,
            label.y - (label.pixels.min_y - label_gap) * scale};
}

bool label_intersection(const ChartBounds& left, const ChartBounds& right) {
    return left.min_x < right.max_x && left.max_x > right.min_x &&
           left.min_y < right.max_y && left.max_y > right.min_y;
}

ChartBounds rotated_symbol_bounds(const SymbolInstance& symbol) {
    const float sine = std::sin(symbol.rotation);
    const float cosine = std::cos(symbol.rotation);
    const float x = symbol.width / 2.0F - symbol.anchor_x;
    const float y = symbol.height / 2.0F - symbol.anchor_y;
    const float center_x = cosine * x - sine * y;
    const float center_y = sine * x + cosine * y;
    const float half_width = (std::abs(cosine) * symbol.width + std::abs(sine) * symbol.height) / 2.0F;
    const float half_height = (std::abs(sine) * symbol.width + std::abs(cosine) * symbol.height) / 2.0F;
    return {center_x - half_width, center_y - half_height, center_x + half_width, center_y + half_height};
}

bool label_crosses_light_ray(const LabelFootprint& label, float scale) {
    if (!label.light.ray_end) {
        return false;
    }
    const auto bounds = label_bounds(label, scale);
    double first = 0.0;
    double last = 1.0;
    // Clip the finite ray to the label's padded bounds on both axes.
    const auto clip = [&](double origin, double end, float low, float high) {
        if (origin == end) {
            return origin >= low && origin <= high;
        }
        const auto low_crossing = (low - origin) / (end - origin);
        const auto high_crossing = (high - origin) / (end - origin);
        const auto [enter, leave] = std::minmax(low_crossing, high_crossing);
        first = std::max(first, enter);
        last = std::min(last, leave);
        return first <= last;
    };
    return clip(label.x, label.light.ray_end->x, bounds.min_x, bounds.max_x) &&
           clip(label.y, label.light.ray_end->y, bounds.min_y, bounds.max_y);
}

bool label_intersection_at_any_zoom(const LabelFootprint& left, const LabelFootprint& right,
                                    float widest_scale) {
    if (left.world_units_per_pixel != 0.0F || right.world_units_per_pixel != 0.0F) {
        return label_intersection(label_bounds(left, widest_scale), label_bounds(right, widest_scale));
    }

    // For fixed-size screen glyphs each bounding-box edge varies linearly in
    // chart coordinates as the scale changes. Intersect the four overlap ranges
    // so an offset label cannot cross another while zooming.
    double lower = 0.0;
    double upper = widest_scale * metresPerDisplayPixel;
    const auto overlaps_axis = [&](double anchor_delta, float left_min, float right_max) {
        const auto edge_delta = left_min - right_max - 2.0F * label_gap;
        if (edge_delta > 0.0F) {
            upper = std::min(upper, -anchor_delta / edge_delta);
        } else if (edge_delta < 0.0F) {
            lower = std::max(lower, -anchor_delta / edge_delta);
        } else if (anchor_delta >= 0.0) {
            return false;
        }
        return lower < upper;
    };
    const double dx = static_cast<double>(left.x) - right.x;
    const double dy = static_cast<double>(right.y) - left.y;
    return overlaps_axis(dx, left.pixels.min_x, right.pixels.max_x) &&
           overlaps_axis(-dx, right.pixels.min_x, left.pixels.max_x) &&
           overlaps_axis(dy, left.pixels.min_y, right.pixels.max_y) &&
           overlaps_axis(-dy, right.pixels.min_y, left.pixels.max_y);
}

bool LabelIndex::overlaps(const LabelFootprint& label, float scale_denominator) const {
    const auto bounds = envelope(label, scale_denominator);
    return visit(bounds, [&](auto id) {
        const auto cell = cells_.find(id);
        return cell != cells_.end() && std::ranges::any_of(cell->second, [&](const auto* other) {
            const auto shared_scale = std::min(scale_denominator, other->max_scale);
            return chart1_
                ? label_intersection(label_bounds(label, shared_scale), label_bounds(*other, shared_scale))
                : label_intersection_at_any_zoom(label, *other, shared_scale);
        });
    });
}

void LabelIndex::insert(const LabelFootprint& label) {
    visit(envelope(label, label.max_scale), [&](auto id) {
        cells_[id].push_back(&label);
        return false;
    });
}

ChartBounds LabelIndex::envelope(const LabelFootprint& label, float scale_denominator) {
    auto bounds = label_bounds(label, scale_denominator);
    bounds.min_x = std::min(bounds.min_x, label.x);
    bounds.min_y = std::min(bounds.min_y, label.y);
    bounds.max_x = std::max(bounds.max_x, label.x);
    bounds.max_y = std::max(bounds.max_y, label.y);
    return bounds;
}

std::optional<PlanePoint> label_offset(LabelFootprint label, const LabelIndex& labels, const LabelIndex& marks) {
    const auto original = label.pixels;
    const bool feature_name = is_feature_name(label.order);
    const auto available = [&] {
        return !labels.overlaps(label, label.max_scale) &&
            (!feature_name || !marks.overlaps(label, label.max_scale)) &&
            (!label.light.flare || !label_intersection(label.pixels, *label.light.flare)) &&
            !label_crosses_light_ray(label, label.max_scale);
    };
    if (available()) return PlanePoint{};
    if (!label.movable) return std::nullopt;

    const double row = original.max_y - original.min_y + 2 * label_gap;
    const double right = 12 - original.min_x;
    const double left = -12 - original.max_x;
    const double center = -(original.min_x + original.max_x) / 2;
    const std::array alternatives{
        PlanePoint{0, -row}, PlanePoint{0, row}, PlanePoint{right, 0}, PlanePoint{left, 0},
        PlanePoint{right, -row}, PlanePoint{left, -row}, PlanePoint{right, row}, PlanePoint{left, row},
        PlanePoint{center, -row}, PlanePoint{center, row}, PlanePoint{center, -2 * row}, PlanePoint{center, 2 * row},
        PlanePoint{0, -2 * row}, PlanePoint{0, 2 * row}, PlanePoint{0, -3 * row}, PlanePoint{0, 3 * row},
        PlanePoint{right, -2 * row}, PlanePoint{left, -2 * row}, PlanePoint{right, 2 * row}, PlanePoint{left, 2 * row},
        PlanePoint{right + 18, -row}, PlanePoint{left - 18, -row},
        PlanePoint{right + 18, row}, PlanePoint{left - 18, row},
    };
    for (const auto offset : alternatives) {
        const auto x = static_cast<float>(offset.x);
        const auto y = static_cast<float>(offset.y);
        label.pixels = {original.min_x + x, original.min_y + y, original.max_x + x, original.max_y + y};
        if (available()) return offset;
    }
    return std::nullopt;
}

void layout_labels(SymbolOutput& output, float compilation_scale, bool chart1) {
    std::ranges::stable_sort(output.labels, [chart1](const auto& a, const auto& b) {
        if (chart1 && a.movable != b.movable) {
            return !a.movable;
        }
        return a.order == b.order ? a.rank < b.rank : a.order < b.order;
    });
    const auto index_scale = std::max(compilation_scale, 1000.0F);
    const auto bin_size = std::max(4.0F, static_cast<float>(index_scale * metresPerDisplayPixel * 100));
    LabelIndex index(bin_size, chart1);
    LabelIndex marks(bin_size, false);
    std::vector<LabelFootprint> mark_footprints;
    if (!chart1 && std::ranges::any_of(output.labels, [](const auto& label) {
            return is_feature_name(label.order);
        })) {
        for (std::size_t layer = 0; layer < text_layer; ++layer) {
            // Only soundings accepted by the text layout can obstruct names.
            if (layer == sounding_layer) continue;
            for (const auto& symbol : output.layers[layer]) {
                if (symbol.world_units_per_pixel != 0 || symbol.clip_triangle != SymbolClipTriangle{}) continue;
                LabelFootprint mark{};
                mark.pixels = rotated_symbol_bounds(symbol);
                mark.x = symbol.x;
                mark.y = symbol.y;
                mark.max_scale = symbol.max_scale > 0 ? std::min(symbol.max_scale, 4 * index_scale) : 4 * index_scale;
                mark_footprints.push_back(mark);
            }
        }
        for (const auto& mark : mark_footprints) marks.insert(mark);
    }
    for (auto& label : output.labels) {
        auto& layer = output.layers[label.layer];
        const auto original_scale = label.max_scale;
        if (chart1) {
            label.max_scale = index_scale;
            const auto shift = shiftChartOneLabel(label, [&] { return index.overlaps(label, label.max_scale); });
            if (shift != 0) {
                for (auto i = label.first; i < label.last; ++i) layer[i].anchor_y -= shift;
            }
            index.insert(label);
            continue;
        }

        // Test visibility at successively closer scales while honoring SCAMIN.
        // Accepted ranges are cached in the ordinary Vulkan symbol buffer.
        const auto feature_name = is_feature_name(label.order);
        const auto near_compilation = index_scale * (feature_name ? 4.0F : 2.0F);
        label.max_scale = original_scale > 0.0F ? std::min(original_scale, near_compilation) : near_compilation;
        auto offset = label_offset(label, index, marks);
        float blocked_scale = label.max_scale;
        while (!offset && label.max_scale > 100.0F) {
            blocked_scale = label.max_scale;
            label.max_scale *= label.movable ? 0.7F : 0.5F;
            offset = label_offset(label, index, marks);
        }
        if (offset) {
            // Find the widest usable scale so a name near a threshold does not
            // disappear for an entire coarse step of the initial search.
            for (int step = 0; feature_name && step < 5 && blocked_scale - label.max_scale > 50; ++step) {
                auto wider = label;
                wider.max_scale = std::midpoint(label.max_scale, blocked_scale);
                if (const auto candidate = label_offset(wider, index, marks)) {
                    label.max_scale = wider.max_scale;
                    offset = candidate;
                } else {
                    blocked_scale = wider.max_scale;
                }
            }
            const auto x = static_cast<float>(offset->x);
            const auto y = static_cast<float>(offset->y);
            label.pixels.min_x += x;
            label.pixels.max_x += x;
            label.pixels.min_y += y;
            label.pixels.max_y += y;
            for (auto i = label.first; i < label.last; ++i) {
                layer[i].anchor_x -= x;
                layer[i].anchor_y -= y;
            }
            index.insert(label);
        }
        for (auto i = label.first; i < label.last; ++i) {
            layer[i].max_scale = offset ? label.max_scale : -1.0F;
        }
    }
    for (auto& layer : output.layers) {
        std::erase_if(layer, [](const auto& instance) { return instance.max_scale < 0.0F; });
    }
}

} // namespace point_detail

} // namespace chart
