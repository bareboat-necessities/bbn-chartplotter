/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/basic_enc/detail.hpp"

namespace chart {

namespace basic_enc_detail {

MeshBuilder::MeshBuilder(Chart chart, Point reference, std::stop_token stop, const std::filesystem::path& workspace,
            const PortrayalSettings& settings, double safetyContour, bool inland, const TileSink& sink )
    : chart_(std::move(chart)), stop_(stop), settings_(settings), safetyContour_(safetyContour),
      inland_(inland), longitude_(reference.x),
      projectedPixel_(metresPerDisplayPixel / std::cos(std::clamp(reference.y, -maximumLatitude, maximumLatitude) *
                                      (std::numbers::pi / 180.0))),
      nativePixel_(projectedPixel_ *
          (chart_.compilationScale ? chart_.compilationScale : defaultScales[chart_.usageBand])),
      tileSize_(std::clamp(512 * nativePixel_, 1024.0, 128'000.0)), store_(workspace, stop), sink_(sink) {
    if (sink_) {
        tileSpool_.emplace(workspace, true);
        coverageSpool_.emplace(workspace, stop);
    }
}

void MeshBuilder::recordReliefAid(std::string_view name, const OGRFeature& feature) {
    const auto aid = reliefAid(name, feature);
    const auto point = aid ? associationAnchor(feature.GetGeometryRef()) : std::nullopt;
    if (point) store_.recordReliefAid(*point, *aid);
}

void MeshBuilder::recordAidSupportBody(std::string_view name, const OGRFeature& feature, std::uint64_t id) {
    if (!id || styleFor(name, feature, settings_, safetyContour_).mark == Mark::none) return;
    const auto point = associationAnchor(feature.GetGeometryRef());
    if (!point) return;
    if (const auto anchor = project(point->x, point->y)) {
        store_.recordSupportBody(*anchor, pointVisibility(name, feature, id));
    }
}

void MeshBuilder::read(std::string_view name, const OGRFeature& feature, std::uint32_t sourceRecord,
                       std::uint64_t identity) {
    selectFeature(sourceRecord);
    const auto* geometry = feature.GetGeometryRef();
    if (!geometry || geometry->IsEmpty()) {
        return;
    }
    if (name == "M_COVR") {
        gatherCoverage(*geometry, number(feature, "CATCOV").value_or(1));
        return;
    }
    const Style style = name == "SOUNDG" ? Style{} : styleFor(name, feature, settings_, safetyContour_);
    featureIdentity_ = identity;
    if (!featureIdentity_) featureIdentity_ = sourceRecord ? sourceRecord : ++anonymousFeature_;
    if (style.mark != Mark::none) {
        markVisibility_ = pointVisibility(name, feature, featureIdentity_);
        // Where marks collide, other dangers give way to rocks, wrecks and obstructions.
        constexpr float otherDangerRank = 1000;
        markRank_ = classifyHazardRank(markRecord(name, feature))
            .value_or(markVisibility_.category == VisibilityClass::hazard ? otherDangerRank : 0);
    }
    if (name == "SOUNDG" || style.fill || style.edge || style.mark != Mark::none) {
        readGeometry(*geometry, name, feature, style);
    }
    if (name != "SOUNDG") {
        readLabel(name, *geometry, feature, style.mark != Mark::none);
    }
}

Chart MeshBuilder::finish() {
    checkStop(stop_);
    selectFeature(0);
    if (tileSpool_) {
        coverageSpool_->replay(8 * tileSize_, [&](GEOSContextHandle_t, const GEOSGeometry* geometry) {
            fill(geometry, Pass::coverage, covered, 0);
        });
    } else if (coverage_) {
        if (excluded_) {
            auto difference = shape(GEOSDifference_r(geos_.handle, coverage_.get(), excluded_.get()));
            if (!difference) {
                throw std::runtime_error("Cannot combine the S-57 cell's coverage and exclusions");
            }
            coverage_ = std::move(difference);
        }
        fill(coverage_.get(), Pass::coverage, covered, 0);
    }
    drawSoundings();
    drawLabels();
    selectFeature(0);
    bool drew = false;
    if (tileSpool_) {
        while (!tiles_.empty()) spillTile(tiles_.begin());
        tileSpool_->replay([&](const Tile& tile) {
            chart_.bounds.merge(tile.bounds);
            sink_(tile);
            drew = true;
        }, stop_);
    } else {
        chart_.tiles.reserve(tiles_.size());
        for (auto& [key, tile] : tiles_) {
            checkStop(stop_);
            if (tile.vertices.empty()) continue;
            chart_.bounds.merge(tile.bounds);
            chart_.tiles.push_back(std::move(tile));
            drew = true;
        }
    }
    if (!drew) {
        throw std::runtime_error("The S-57 cell has no supported drawable features");
    }
    if (failedPolygons_) {
        std::clog << chart_.name << ": skipped " << failedPolygons_
                  << " area fills that GEOS could not triangulate\n";
    }
    return std::move(chart_);
}

std::optional<Point> MeshBuilder::project(double longitude, double latitude) const {
    if (!std::isfinite(longitude) || !std::isfinite(latitude) || std::abs(latitude) > 90) {
        return std::nullopt;
    }
    // Unwrap around a reference within this cell. The renderer can replicate
    // the resulting short projected interval at either side of the dateline.
    return mercator(longitude_ + std::remainder(longitude - longitude_, 360.0), latitude);
}

double MeshBuilder::geometryLimit(std::string_view name, const OGRFeature& feature, const Style& style) const {
    const auto contour = name == "DEPCNT" ? number(feature, "VALDCO") : std::nullopt;
    if (number(feature, "GRUP") == 1 || contour == safetyContour_ || contour == settings_.shallow_contour) {
        return 0;
    }
    if (style.details) return limit(feature, 2);
    const auto cutoff = scaleLimit(feature);
    return std::isfinite(cutoff) ? cutoff : 0;
}

void MeshBuilder::spillTile(std::map<TileKey, Tile>::iterator entry) {
    checkStop(stop_);
    if (sourceTile_ == &entry->second) finishFeatureRange();
    if (!entry->second.vertices.empty()) tileSpool_->append(entry->second, entry->first.x, entry->first.y);
    tiles_.erase(entry);
}

void MeshBuilder::selectFeature(std::uint32_t sourceRecord, float sourceDepth) {
    finishFeatureRange();
    sourceRecord_ = sourceRecord;
    sourceDepth_ = sourceDepth;
}

} // namespace basic_enc_detail

} // namespace chart
