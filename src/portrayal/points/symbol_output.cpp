/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/points/detail.hpp"

namespace chart {

namespace point_detail {

VisibilityMetadata instructionVisibility(VisibilityMetadata feature, const Placement& placement) {
    if (placement.rule_scale > 0) feature.ruleScale = placement.rule_scale;
    // Community observations participate in screen-space collisions even
    // when their corresponding ENC lookup belongs to Display Base.
    feature.mandatory = !placement.enforceSourceScale && (feature.mandatory || placement.display_base);
    feature.ruleOverridesSource |= placement.ignores_source_scale && !placement.enforceSourceScale;
    return feature;
}

PointGeometry::PointGeometry(const EncPoint& point, const PortrayalAtlas& atlas, EncScene& scene, bool enabled,
              bool runtime)
    : origin_{point.x, point.y}, atlas_(atlas), triangles_(scene.triangles),
      metadata_(scene.pointRuns), firstRun_(metadata_.size()), runtime_(runtime),
      scale_(enabled ? number<double>(get(point, "PORTRAYAL_METRES_PER_MM")).value_or(default_metres_per_mm) : 0.0),
      source_record_(point.source_record) {}

bool PointGeometry::instruction(std::string_view operation, std::string_view argument, float max_scale,
                 VisibilityMetadata visibility) {
    if (!(scale_ > 0)) {
        return false;
    }
    const auto fields = split(argument);
    if (operation == "ArcByRadius") {
        center_ = {origin_.x + number<double>(fields[0]).value_or(0) * scale_,
                   origin_.y + number<double>(fields[1]).value_or(0) * scale_};
        radius_ = number<double>(fields[2]).value_or(0) * scale_;
        direction_ = number<double>(fields[3]).value_or(0);
        sweep_ = std::clamp(number<double>(fields[4]).value_or(0), -360.0, 360.0);
        geometry_ = Geometry::arc;
        local_ray_ = false;
    } else if (operation == "AugmentedRay") {
        direction_ = number<double>(fields[1]).value_or(0);
        geographic_ray_ = fields[2] == "GeographicCRS";
        local_ray_ = fields[2] == "LocalCRS";
        const auto world_scale = local_ray_ ? scale_ : 1.0;
        length_ = number<double>(fields[3]).value_or(0) * world_scale;
        geometry_ = Geometry::ray;
    } else if (operation == "SimpleLineStyle") {
        dash_ = fields[0] == "dash";
        width_ = number<double>(fields[1]).value_or(0) * scale_;
        color_ = atlas_.colors.color(fields[2]);
    } else if (operation == "LineInstruction" && argument == "_simple_" && width_ > 0 && color_ != 0) {
        max_scale_ = max_scale;
        visibility_ = visibility;
        visibility_.parent = visibility.feature;
        visibility_.dependentGeometry = true;
        if (geometry_ == Geometry::arc && radius_ > 0 && sweep_ != 0) {
            return arc();
        }
        if (geometry_ == Geometry::ray && length_ > 0) {
            return ray();
        }
    } else if (operation == "ClearGeometry") {
        geometry_ = Geometry::none;
    }
    return false;
}

std::array<std::string_view, 5> PointGeometry::split(std::string_view arguments) {
    std::array<std::string_view, 5> fields{};
    for (auto& field : fields) {
        const auto comma = arguments.find(',');
        field = arguments.substr(0, comma);
        if (comma == std::string_view::npos) {
            break;
        }
        arguments.remove_prefix(comma + 1);
    }
    return fields;
}

void PointGeometry::quad(PlanePoint a, PlanePoint b, PlanePoint c, PlanePoint d) {
    const std::array<PlanePoint, 6> vertices{a, b, c, b, d, c};
    for (const auto& point : vertices) {
        triangles_.push_back({.x = static_cast<float>(point.x), .y = static_cast<float>(point.y),
                              .color = color_, .layer = ChartLayer::symbols, .max_scale = max_scale_,
                              .source_record = source_record_});
    }
    if (runtime_) {
        const auto first = triangles_.size() / 3 - 2;
        const auto anchor = display_sized() ? std::optional(Point{origin_.x, origin_.y}) : std::nullopt;
        if (metadata_.size() == firstRun_ || metadata_.back().visibility != visibility_ ||
            metadata_.back().displayAnchor != anchor ||
            metadata_.back().first + metadata_.back().count != first) {
            metadata_.push_back({first, 2, visibility_, {}, anchor});
        } else {
            metadata_.back().count += 2;
        }
    }
}

bool PointGeometry::arc() {
    const int parts = static_cast<int>(std::ceil(std::abs(sweep_) / 3));
    const auto half = width_ / 2;
    const auto near = std::max(0.0, radius_ - half);
    const auto far = radius_ + half;
    for (int i = 0; i < parts; ++i) {
        if (dash_ && i % 3 == 2) {
            continue;
        }
        const auto start = direction_ + sweep_ * i / parts;
        const auto end = direction_ + sweep_ * (i + 1) / parts;
        quad(offset(center_, start, near), offset(center_, start, far),
             offset(center_, end, near), offset(center_, end, far));
    }
    return true;
}

bool PointGeometry::ray() {
    // The catalogue emits a short local leg for ordinary light sectors and a
    // distance in metres for a directional light.
    if (geographic_ray_) {
        geographic_ray_end_ = offset(origin_, direction_, length_);
    }
    const auto increment = dash_ ? std::max(width_ * 9, length_ / 2'000) : length_;
    const auto extent = dash_ ? increment * 2 / 3 : length_;
    for (double distance = 0; distance < length_; distance += increment) {
        const auto start = offset(origin_, direction_, distance);
        const auto end = offset(origin_, direction_, std::min(distance + extent, length_));
        quad(offset(start, direction_ - 90, width_ / 2), offset(start, direction_ + 90, width_ / 2),
             offset(end, direction_ - 90, width_ / 2), offset(end, direction_ + 90, width_ / 2));
    }
    return true;
}

bool is_feature_name(LabelOrder order) {
    return order == LabelOrder::feature_name || order == LabelOrder::berth_name;
}

LabelOrder feature_name_order(std::string_view feature_class) {
    return feature_class == "ACHBRT" || feature_class == "BERTHS" ?
        LabelOrder::berth_name : LabelOrder::feature_name;
}

LayoutKind layout_kind(LabelOrder order) {
    switch (order) {
    case LabelOrder::navigation: return LayoutKind::navigationText;
    case LabelOrder::sounding: return LayoutKind::sounding;
    case LabelOrder::feature_name: return LayoutKind::name;
    case LabelOrder::berth_name: return LayoutKind::berthName;
    default: return LayoutKind::text;
    }
}

LayoutKind markKind(VisibilityClass category) {
    using enum VisibilityClass;
    return category == landfall || category == offshoreAid || category == channelAid ? LayoutKind::aid : LayoutKind::symbol;
}

bool SymbolOutput::emit(std::string_view name, float world_x, float world_y, const Placement& placement,
          bool count_missing) {
    const auto symbol = atlas.symbols.find(std::string(name));
    if (symbol == atlas.symbols.end()) {
        stats.missing_symbols += count_missing ? 1U : 0U;
        return false;
    }
    const auto& entry = symbol->second;
    const auto angle = placement.rotation_degrees * rad_per_degree;
    const auto sin_angle = std::sin(angle);
    const auto cos_angle = std::cos(angle);
    const auto dx = placement.x * portrayal_pixels_per_mm;
    const auto dy = -placement.y * portrayal_pixels_per_mm;
    // The Vulkan shader rotates the quad about its feature position. Convert the
    // portrayal-space offset back into that quad's local coordinate system.
    auto& layer = layers[static_cast<std::size_t>(placement.priority)];
    auto& instance = layer.emplace_back(
        world_x, world_y, entry.width * placement.scale, entry.height * placement.scale,
        entry.anchor_x * placement.scale - (cos_angle * dx + sin_angle * dy),
        entry.anchor_y * placement.scale - (cos_angle * dy - sin_angle * dx),
        entry.u0, entry.v0, entry.u1, entry.v1, angle, placement.max_scale,
        placement.world_units_per_pixel);
    instance.source_record = source_record;
    instance.sourceOrder = sourceOrder;
    instance.portrayalPriority = static_cast<std::uint8_t>(placement.priority);
    instance.visibility = visibility;
    return true;
}

void SymbolOutput::mark(std::size_t layer, std::uint32_t group, LayoutKind kind) {
    auto& instance = layers[layer].back();
    instance.layout_group = group;
    instance.layout_kind = kind;
}

void SymbolOutput::prepare_view_labels() {
    std::unordered_set<std::uint64_t> bodies;
    for (auto& layer : layers) {
        for (auto& symbol : layer) {
            if (symbol.visibility.feature == 0 || symbol.layer == ChartLayer::soundings ||
                &layer == &layers[text_layer]) continue;
            bodies.insert(symbol.visibility.feature);
            if (symbol.layout_group == 0) {
                symbol.layout_group = ++next_group;
                symbol.layout_kind = markKind(symbol.visibility.category);
            }
        }
    }
    for (const auto& label : labels) {
        const auto group = ++next_group;
        const auto kind = layout_kind(label.order);
        for (auto i = label.first; i < label.last; ++i) {
            auto& symbol = layers[label.layer][i];
            symbol.layout_group = group;
            symbol.layout_kind = kind;
            symbol.layout_rank = label.rank;
            symbol.layout_movable = label.movable;
            // A named feature may have no marker. Such a label can stand
            // on its own, while labels of drawn marks follow the body.
            auto& visibility = symbol.visibility;
            if (visibility.parent == visibility.feature && !bodies.contains(visibility.feature)) visibility.parent = 0;
        }
    }
}

void SymbolOutput::label_footprint(std::size_t layer, std::size_t first, LabelOrder order, float rank,
                     bool movable, LightLabelObstacles light, bool paperCaption) {
    const auto& instances = layers[layer];
    if (first == instances.size()) {
        return;
    }
    const auto bounds = [](const SymbolInstance& glyph) {
        return glyph.rotation != 0 ? rotated_symbol_bounds(glyph)
            : ChartBounds{-glyph.anchor_x, -glyph.anchor_y, glyph.width - glyph.anchor_x, glyph.height - glyph.anchor_y};
    };
    const auto& head = instances[first];
    auto offsets = bounds(head);
    for (auto i = first + 1; i < instances.size(); ++i) {
        const auto glyph = bounds(instances[i]);
        offsets.min_x = std::min(offsets.min_x, glyph.min_x);
        offsets.min_y = std::min(offsets.min_y, glyph.min_y);
        offsets.max_x = std::max(offsets.max_x, glyph.max_x);
        offsets.max_y = std::max(offsets.max_y, glyph.max_y);
    }
    labels.push_back({offsets, head.x, head.y, head.world_units_per_pixel, head.max_scale,
                      layer, first, instances.size(), order, rank, movable, light, paperCaption});
}

void SymbolOutput::emit_motif(const EncPoint& point, bool interactive) {
    const auto& motif = *point.motif;
    const int priority = motif.clip ? 1 : 13;
    if (!emit(motif.glyph, point.x, point.y,
              {.priority = priority, .rotation_degrees = motif.rotation_degrees, .max_scale = motif.max_scale})) {
        return;
    }
    auto& layer = layers[static_cast<std::size_t>(priority)];
    auto& instance = layer.back();
    instance.world_units_per_pixel = motif.metres_per_mm / portrayal_pixels_per_mm;
    // Only line decorations have no polygon clip. They follow their
    // line through rotation and tilt, but stop growing at atlas size.
    // Area patterns must keep their geographic size and exact clipping.
    if (interactive && !motif.clip) {
        instance.layer = ChartLayer::contours;
        instance.world_units_per_pixel = -instance.world_units_per_pixel;
    }
    instance.clip_triangle = motif.clip_triangle;
    if (!motif.clip || motif.clip_triangle != SymbolClipTriangle{}) {
        return;
    }

    const auto& bounds = *motif.clip;
    const auto scale = instance.world_units_per_pixel;
    const auto left = std::max(0.0F, (bounds.min_x - point.x) / scale + instance.anchor_x);
    const auto right = std::min(instance.width, (bounds.max_x - point.x) / scale + instance.anchor_x);
    const auto top = std::max(0.0F, (point.y - bounds.max_y) / scale + instance.anchor_y);
    const auto bottom = std::min(instance.height, (point.y - bounds.min_y) / scale + instance.anchor_y);
    if (right <= left || bottom <= top) {
        layer.pop_back();
        return;
    }
    const auto width = instance.width;
    const auto height = instance.height;
    const auto u0 = instance.u0;
    const auto v0 = instance.v0;
    instance.u0 = std::lerp(u0, instance.u1, left / width);
    instance.u1 = std::lerp(u0, instance.u1, right / width);
    instance.v0 = std::lerp(v0, instance.v1, top / height);
    instance.v1 = std::lerp(v0, instance.v1, bottom / height);
    instance.width = right - left;
    instance.height = bottom - top;
    instance.anchor_x -= left;
    instance.anchor_y -= top;
}

} // namespace point_detail

} // namespace chart
