/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

void MeshBuilder::pixelTriangle(Tile& tile, Point point, Point a, Point b, Point c, Color color) {
    append(tile, point, a, color);
    append(tile, point, b, color);
    append(tile, point, c, color);
}

void MeshBuilder::pixelStroke(Tile& tile, Point point, Point a, Point b, double width, Color color) {
    const double dx = b.x - a.x;
    const double dy = b.y - a.y;
    const double length = std::hypot(dx, dy);
    const Point perpendicular{-dy * width * 0.5 / length, dx * width * 0.5 / length};
    quad(tile, point, point, {a.x + perpendicular.x, a.y + perpendicular.y},
         {a.x - perpendicular.x, a.y - perpendicular.y},
         {b.x + perpendicular.x, b.y + perpendicular.y},
         {b.x - perpendicular.x, b.y - perpendicular.y}, color);
}

std::optional<MeshBuilder::DepthDigits> MeshBuilder::depthDigits(double metres, SoundingUnit unit) {
    if (!std::isfinite(metres) || std::abs(metres) > 40'000) {
        return std::nullopt;
    }
    const auto depth = displaySoundingDepth(metres, unit);
    const int precision = depth < 31 ? 10 : 1;
    // Truncate toward the shoaler value. nextafter protects exact
    // decimal values from binary representation error.
    const auto scaled = static_cast<int>(std::floor(std::nextafter(
        depth * precision, std::numeric_limits<double>::infinity())));
    const int magnitude = std::abs(scaled);
    DepthDigits digits;
    const auto [end, error] = std::to_chars(digits.whole.data(), digits.whole.data() + digits.whole.size(),
                                            magnitude / precision);
    if (error != std::errc{}) {
        return std::nullopt;
    }
    digits.count = static_cast<std::size_t>(end - digits.whole.data());
    digits.tenth = static_cast<unsigned>(magnitude % precision);
    return digits;
}

int MeshBuilder::depthDigitsWidth(const DepthDigits& digits) {
    const auto& font = depthFont();
    int width = digits.tenth != 0 ? font.tenths[digits.tenth].advance : 0;
    for (std::size_t i = 0; i < digits.count; ++i) {
        width += font.whole[digits.whole[i] - '0'].advance;
    }
    return width;
}

void MeshBuilder::drawDepthGlyph(Tile& tile, Point point, Point offset, const DepthGlyph& glyph, Color color) {
    for (const auto& box : glyph.ink) {
        const auto alpha = ((color >> 24) * box.alpha + 127) / 255;
        const Color shade = (color & 0x00FFFFFFU) | (alpha << 24);
        pixelBox(tile, point, offset.x + box.x, offset.y + box.y, box.width, box.height, shade);
    }
}

double MeshBuilder::depthText(Tile& tile, Point point, double depth, double baseline, Color color) {
    const auto digits = depthDigits(depth, tile.soundingUnit);
    if (!digits) {
        return 0;
    }
    const auto& font = depthFont();
    const double width = depthDigitsWidth(*digits);
    double x = -width * 0.5;
    for (std::size_t i = 0; i < digits->count; ++i) {
        const auto& glyph = font.whole[digits->whole[i] - '0'];
        drawDepthGlyph(tile, point, {x, baseline}, glyph, color);
        x += glyph.advance;
    }
    if (digits->tenth != 0) {
        drawDepthGlyph(tile, point, {x, baseline - 1.0}, font.tenths[digits->tenth], color);
    }
    if (depth < 0) {
        pixelStroke(tile, point, {-width * 0.5, baseline - 2.4}, {width * 0.5, baseline - 2.4},
                    0.9, color);
    }
    return width;
}

double MeshBuilder::drawDepthLabel(Pass pass, double cutoff, Point point, double depth, double baseline,
                      VisibilityMetadata visibility) {
    double width = 0;
    const auto group = nextLayoutGroup();
    for (const auto unit : soundingUnits) {
        auto& tile = tileFor(pass, cutoff, point, ChartLayer::symbols, unit);
        const auto first = static_cast<std::uint32_t>(tile.vertices.size());
        width = std::max(width, depthText(tile, point, depth, baseline, ink));
        markAnnotation(tile, group, first, visibility.parent ? LayoutKind::navigationText : LayoutKind::text,
                       visibility);
    }
    return width;
}

void MeshBuilder::drawSounding(Tile& tile, const Sounding& sounding) const {
    constexpr double baseline = -4.5;
    const auto color = sounding.depth && *sounding.depth > settings_.safety_depth ? shore : ink;
    double width{};
    if (sounding.depth) {
        width = depthText(tile, sounding.point, *sounding.depth, baseline, color);
    } else {
        const auto& glyph = depthFont().unknown;
        width = glyph.advance;
        drawDepthGlyph(tile, sounding.point, {-width * 0.5, baseline}, glyph, color);
    }
    if (sounding.swept) {
        pixelStroke(tile, sounding.point, {-width * 0.5 - 1.5, 7}, {width * 0.5 + 1.5, 7},
                    0.9, color);
    }
    if (sounding.uncertain) {
        const auto edge = [&](double turn) {
            const auto angle = turn * 2 * std::numbers::pi;
            return Point{(width * 0.5 + 3) * std::cos(angle), 8.0 * std::sin(angle)};
        };
        constexpr int dashes = 12;
        for (int index = 0; index < dashes; ++index) {
            const auto start = static_cast<double>(index) / dashes;
            pixelStroke(tile, sounding.point, edge(start), edge(start + 0.42 / dashes), 0.85, color);
        }
    }
}

Bounds MeshBuilder::soundingTextOffsets(const Sounding& sounding) {
    int width = 0;
    if (sounding.depth) {
        for (const auto unit : soundingUnits) {
            if (const auto digits = depthDigits(*sounding.depth, unit)) {
                width = std::max(width, depthDigitsWidth(*digits));
            }
        }
    } else {
        width = depthFont().unknown.advance;
    }
    const double halfWidth = width * 0.5 +
        (sounding.uncertain ? 3.5 : sounding.swept ? 2.0 : 0.75);
    const double bottom = sounding.uncertain ? -8.5 : sounding.depth.value_or(0) < 0 ? -8.0 : -6.0;
    const double top = sounding.uncertain ? 8.5 : sounding.swept ? 7.5 : 6.0;
    return {-halfWidth, bottom, halfWidth, top};
}

bool MeshBuilder::depthTextCollision(Point sounding, Bounds text, Point obstacle, Bounds footprint,
                               double farthest, double closest) {
    if (farthest < closest) {
        return false;
    }
    // Both footprints are fixed in logical pixels. Their anchor separation
    // is proportional to 1 / mpp, so test the common visible scale interval.
    double minimum = 1 / farthest;
    double maximum = 1 / closest;
    const auto overlaps = [&](double distance, double low, double high) {
        if (distance == 0) {
            return low <= 0 && high >= 0;
        }
        const auto [enter, exit] = std::minmax({low / distance, high / distance});
        minimum = std::max(minimum, enter);
        maximum = std::min(maximum, exit);
        return minimum <= maximum;
    };
    return overlaps(sounding.x - obstacle.x, footprint.west - text.east, footprint.east - text.west) &&
           overlaps(sounding.y - obstacle.y, footprint.south - text.north, footprint.north - text.south);
}

void MeshBuilder::addSounding(const OGRPoint& point, Point projected, const OGRFeature& feature) {
    auto depth = number(feature, "DEPTH");
    if (!depth && point.Is3D() && std::isfinite(point.getZ())) {
        depth = point.getZ();
    }
    const auto positionQuality = number(feature, "QUAPOS");
    bool uncertain = hasCode(feature, "STATUS", 18) ||
        (positionQuality && *positionQuality >= 2 && *positionQuality <= 9);
    enc_codes::fieldCodes(feature, "QUASOU", [&](int code) {
        if (code == 2) {
            depth.reset();
        }
        uncertain |= code == 3 || code == 4 || code == 5 || code == 8 || code == 9;
    });
    if (depth && std::abs(*depth) > 12'000) {
        depth.reset();
    }
    const bool swept = hasCode(feature, "TECSOU", 4) || hasCode(feature, "TECSOU", 6);
    store_.addSounding({projected, depth, scaleLimit(feature), uncertain, swept, 0, sourceRecord_,
                        sourceScale(feature), hasCode(feature, "EXPSOU", 2)});
}

void MeshBuilder::drawSoundings() {
    // Admit shallower values first, retaining earlier choices when a finer
    // band adds detail. Preserve exact SCAMIN within each band.
    constexpr double closest = 0.025;
    const double initial = std::max(nativePixel_ * 1.6, closest);
    const auto obstacle = store_.maxObstacle();
    auto remaining = store_.soundingCount();
    for (double mpp = initial; remaining != 0;) {
        checkStop(stop_);
        const double next = std::max(mpp / std::numbers::sqrt2, closest);
        const double spacingX = 19 * mpp;
        const double spacingY = 15 * mpp;
        const auto cell = [&](Point point) {
            return std::pair{static_cast<std::int64_t>(std::floor(point.x / spacingX)),
                             static_cast<std::int64_t>(std::floor(point.y / spacingY))};
        };
        store_.clearPoints();
        store_.soundings([&](sqlite3_int64, const Sounding& sounding) {
            if (sounding.visibleCutoff > 0.0F) {
                const auto [x, y] = cell(sounding.point);
                store_.putPoint(x, y, sounding.point);
            }
        });
        store_.soundings([&](sqlite3_int64 id, const Sounding& sounding) {
            checkStop(stop_);
            if (sounding.visibleCutoff != 0.0F || sounding.scaleLimit < next) return;
            const auto [x, y] = cell(sounding.point);
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (const auto neighbor = store_.pointAt(x + dx, y + dy); neighbor &&
                        std::abs(sounding.point.x - neighbor->x) < spacingX &&
                        std::abs(sounding.point.y - neighbor->y) < spacingY) {
                        return;
                    }
                }
            }
            if (obstacle.x != 0) {
                const auto rect = soundingTextOffsets(sounding);
                const double xMargin = (rect.east + obstacle.x) * mpp;
                const double yMargin = (std::max(-rect.south, rect.north) + obstacle.y) * mpp;
                const Bounds search{sounding.point.x - xMargin, sounding.point.y - yMargin,
                                    sounding.point.x + xMargin, sounding.point.y + yMargin};
                if (store_.anyObstacle(search, [&](const DepthObstacle& item) {
                    const double cutoff = item.cutoff > 0 ? item.cutoff : mpp;
                    const double farthest = std::min({cutoff, mpp, sounding.scaleLimit});
                    return depthTextCollision(sounding.point, rect, item.point, item.offsets, farthest, closest);
                })) return;
            }
            store_.soundingCutoff(id, std::min(sounding.scaleLimit, mpp));
            store_.putPoint(x, y, sounding.point);
            --remaining;
        });
        if (mpp == closest) break;
        mpp = next;
    }
    store_.soundings([&](sqlite3_int64, const Sounding& sounding) {
        if (sounding.visibleCutoff == 0.0F) return;
        checkStop(stop_);
        selectFeature(sounding.sourceRecord, sounding.depth ? static_cast<float>(*sounding.depth)
                                                             : std::numeric_limits<float>::quiet_NaN());
        const auto group = nextLayoutGroup();
        const VisibilityMetadata visibility{.feature = static_cast<std::uint64_t>(group) << 32U,
            .sourceScale = sounding.sourceScale, .category = VisibilityClass::sounding,
            .source = sounding.sourceScale ? ScaleSource::s57 : ScaleSource::none,
            .isolatedSounding = sounding.exceptionalShoal};
        const auto rank = static_cast<float>(sounding.depth.value_or(std::numeric_limits<float>::max()));
        for (const auto unit : soundingUnits) {
            auto& tile = tileFor(Pass::soundings, sounding.visibleCutoff, sounding.point,
                                 ChartLayer::soundings, unit);
            const auto first = static_cast<std::uint32_t>(tile.vertices.size());
            drawSounding(tile, sounding);
            markAnnotation(tile, group, first, LayoutKind::sounding, visibility, rank);
        }
    });
}

} // namespace basic_enc_detail

} // namespace chart
