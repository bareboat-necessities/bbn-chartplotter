/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/loading/detail.hpp"

namespace chart {

namespace relief_loader_detail {

int rasterRequestIntervals(ReliefTile tile) {
    // Preserve the native crop padding used by the raw cache at each scale.
    if (tile.zoom >= 17) return 128;
    if (tile.zoom >= 14) return 96;
    if (tile.zoom >= 10) return 64;
    if (tile.zoom >= 7) return 48;
    return 32;
}

double latitude(double y) {
    return std::atan(std::sinh(y / (metersPerDegree / radians))) / radians;
}

Bounds geographic(Bounds bounds) {
    return {bounds.west / metersPerDegree, latitude(bounds.south),
            bounds.east / metersPerDegree, latitude(bounds.north)};
}

TileRange tileRange(Bounds bounds, int zoom) {
    const int count = 1 << zoom;
    const double span = worldWidth / count;
    const auto index = [&](double coordinate) {
        return static_cast<int>(std::floor((coordinate + worldWidth * 0.5) / span));
    };
    const int minX = index(bounds.west);
    return {minX, std::clamp(index(bounds.east), minX, minX + count - 1),
            std::clamp(index(-bounds.north), 0, count - 1),
            std::clamp(index(-bounds.south), 0, count - 1)};
}

std::size_t maximumTileCount(Bounds footprint, int zoom) {
    const int side = 1 << zoom;
    const double span = worldWidth / side;
    // A partly covered tile at either edge can increase the count as the view pans.
    // Leave room for rounding when a translated edge lands on a tile boundary.
    constexpr double roundoff = 8 * std::numeric_limits<double>::epsilon() * worldWidth;
    const auto axis = [&](double extent) {
        return static_cast<std::size_t>(std::min<double>(side, std::ceil((extent + roundoff) / span) + 1));
    };
    return axis(footprint.east - footprint.west) * axis(footprint.north - footprint.south);
}

std::vector<ReliefTile> tilesIn(Bounds bounds, int zoom) {
    const auto range = tileRange(bounds, zoom);
    const int count = 1 << zoom;
    std::vector<ReliefTile> result;
    result.reserve(range.count());
    for (int y = range.minY; y <= range.maxY; ++y) {
        for (int x = range.minX; x <= range.maxX; ++x) {
            result.push_back({zoom, (x % count + count) % count, y});
        }
    }
    return result;
}

Bounds prefetchExtent(Point center, double angle) {
    const double latitudeRadians = latitude(center.y) * radians;
    const double latitudeDelta = angle / radians;
    const double longitudeDelta = std::sin(angle) >= std::cos(latitudeRadians) ? 180.0 :
        std::asin(std::sin(angle) / std::cos(latitudeRadians)) / radians;
    return {center.x - longitudeDelta * metersPerDegree,
            mercator(0, latitudeRadians / radians - latitudeDelta).y,
            center.x + longitudeDelta * metersPerDegree,
            mercator(0, latitudeRadians / radians + latitudeDelta).y};
}

double distanceRank(Bounds bounds, Point center) {
    const double sine = std::sin(center.y * radians);
    const double cosine = std::cos(center.y * radians);
    const double delta = std::abs(std::remainder(bounds.center().x - center.x, 360.0));
    const double gap = std::max(0.0, delta - (bounds.east - bounds.west) * 0.5);
    const double factor = cosine * std::cos(gap * radians);
    const auto proximity = [&](double lat) { return sine * std::sin(lat) + factor * std::cos(lat); };
    const double south = bounds.south * radians;
    const double north = bounds.north * radians;
    const double closest = std::clamp(std::atan2(sine, factor), south, north);
    return 1 - std::min(1.0, std::max({proximity(closest), proximity(south), proximity(north)}));
}

double distanceRank(ReliefTile tile, Point center) {
    return distanceRank(geographic(reliefTileBounds(tile)), center);
}

void sortByDistance(std::vector<ReliefTile>& tiles, Point center) {
    std::vector<std::pair<double, ReliefTile>> ranked;
    ranked.reserve(tiles.size());
    for (const auto tile : tiles) ranked.emplace_back(distanceRank(tile, center), tile);
    std::ranges::sort(ranked);
    std::ranges::transform(ranked, tiles.begin(), &std::pair<double, ReliefTile>::second);
}

bool globalSource(Source source) { return source == Source::etopo || source == Source::gebco; }

ReliefTile sourceTile(Source source, ReliefTile tile) {
    // Neighboring terrain tiles share a grid crop at source scale.
    int finestCrop = tile.zoom;
    switch (source) {
        case Source::gebco:
        case Source::ibcso: finestCrop = 10; break;
        case Source::ibcao: finestCrop = 11; break;
        case Source::ausBathyTopo: finestCrop = 12; break;
        case Source::pacificBathymetry: finestCrop = 15; break;
        case Source::etopo:
        case Source::noaaCrm:
        case Source::aw3d30:
        case Source::nasadem:
        case Source::srtm: finestCrop = 13; break;
        case Source::mapzen: finestCrop = 14; break;
        default: break;
    }
    if (tile.zoom > finestCrop) {
        const int shift = tile.zoom - finestCrop;
        return {finestCrop, tile.x >> shift, tile.y >> shift};
    }
    return tile;
}

std::string_view sourceName(Source source) { return reliefProviderInfo(source).key; }

int minimumSourceZoom(Source source) {
    switch (source) {
    case Source::usgs: return usgsDetailZoom;
    case Source::pacificBathymetry: return 14;
    case Source::ibcao:
    case Source::aw3d30:
    case Source::copernicus30: return 11;
    case Source::linzCoastal: return 10;
    case Source::ibcso: return 7;
    case Source::copernicus90:
    case Source::ausBathyTopo:
    case Source::noaaCrm:
    case Source::gmrt:
    case Source::emodnet:
    case Source::chsNonna:
    case Source::nasadem:
    case Source::srtm:
    case Source::bluetopo: return 9;
    default: return 1;
    }
}

bool mayCover(Source source, Bounds area) {
    const auto intersects = [&](Bounds coverage) {
        const double shift = std::round((area.center().x - coverage.center().x) / 360.0) * 360.0;
        coverage.west += shift;
        coverage.east += shift;
        return area.intersects(coverage);
    };
    switch (source) {
        case Source::bluetopo: return intersects({-139, 16, -63, 61});
        case Source::emodnet: return intersects({-36, 15, 43, 90}) || intersects({-70.5, 11, -59.5, 19});
        case Source::ausBathyTopo: return intersects(ausBathyTopo2023Bounds);
        case Source::noaaCrm: return noaaCrmMayCover(area);
        case Source::pacificBathymetry: return pacificBathymetryMayCover(area);
        case Source::ibcso: return area.south < -50;
        case Source::ibcao: return ibcaoMayCover(area);
        case Source::chsNonna: return intersects({-145, 39, -42, 85.05113});
        case Source::linzCoastal: return intersects({166, -48, 179, -33});
        case Source::srtm: return area.north > -56 && area.south < 60;
        case Source::nasadem: return area.north > -56 && area.south < 61;
        case Source::aw3d30: return area.north > -84 && area.south < 84;
        case Source::usgs: return std::ranges::any_of(usgsRanges, intersects);
        default: return true;
    }
}

bool admitsDownload(Source source, ReliefTile tile) {
    return tile.zoom >= minimumSourceZoom(source) && mayCover(source, geographic(reliefTileBounds(tile)));
}

ReliefRequests reliefDownloadTiles(Bounds extent, Point center, ReliefProviderSelection enabled,
                                   std::optional<double> distanceLimit) {
    // Match the nominal scale for an area fitted in the default window.
    constexpr Point overviewSize{1280, 800};
    const auto metersPerPixel = std::max((extent.east - extent.west) / overviewSize.x,
                                         (extent.north - extent.south) / overviewSize.y);
    const auto detail = reliefZoom(metersPerPixel, [&](int zoom) { return tileRange(extent, zoom).count(); });
    const auto inside = [&](ReliefTile tile) { return !distanceLimit || distanceRank(tile, center) <= *distanceLimit; };
    const auto intersection = [](Bounds a, Bounds b) {
        return Bounds{std::max(a.west, b.west), std::max(a.south, b.south),
                      std::min(a.east, b.east), std::min(a.north, b.north)};
    };
    const auto collectUsgs = [&](int zoom, std::set<ReliefTile>& accepted) {
        const int side = 1 << zoom;
        const double span = worldWidth / side;
        const double half = worldWidth / 2;
        const auto visit = [&](const auto& self, TileRange range, Bounds coverage) -> bool {
            const Bounds grid{range.minX * span - half, half - (range.maxY + 1) * span,
                              (range.maxX + 1) * span - half, half - range.minY * span};
            const auto overlap = intersection(grid, coverage);
            if (!overlap.valid() || (distanceLimit && distanceRank(geographic(overlap), center) > *distanceLimit)) {
                return true;
            }
            if (range.minX == range.maxX && range.minY == range.maxY) {
                accepted.insert({zoom, (range.minX % side + side) % side, range.minY});
                return accepted.size() <= maxVisible;
            }
            // Entire blocks outside the circle are rejected before visiting
            // individual tiles, even for a large radius grazing US coverage.
            auto second = range;
            if (range.maxX - range.minX >= range.maxY - range.minY) {
                range.maxX = range.minX + (range.maxX - range.minX) / 2;
                second.minX = range.maxX + 1;
            } else {
                range.maxY = (range.minY + range.maxY) / 2;
                second.minY = range.maxY + 1;
            }
            return self(self, range, coverage) && self(self, second, coverage);
        };
        for (const auto range : usgsRanges) {
            const auto lower = mercator(range.west, range.south);
            const auto upper = mercator(range.east, range.north);
            const double nearest = std::round((extent.center().x - (lower.x + upper.x) * 0.5) / worldWidth);
            for (const int copy : {-1, 0, 1}) {
                const double shift = (nearest + copy) * worldWidth;
                const auto coverage = intersection(extent, {lower.x + shift, lower.y, upper.x + shift, upper.y});
                if (coverage.valid() && !visit(visit, tileRange(coverage, zoom), coverage)) return false;
            }
        }
        return true;
    };

    ReliefRequests requests;
    const auto area = geographic(extent);
    for (const auto source : sources) {
        const auto index = sourceIndex(source);
        if (!enabled[index] || !mayCover(source, area)) continue;
        std::set<ReliefTile> selected;
        const auto collect = [&](int zoom) {
            std::set<ReliefTile> accepted;
            if (source == Source::usgs) {
                if (collectUsgs(zoom, accepted)) selected.merge(accepted);
                else requests.capped[index] = true;
                return;
            }
            // Restrict CLI requests to the selected viewport/near-radius
            // scale instead of silently requesting thousands of fine crops.
            if (tileRange(extent, zoom).count() > maxVisible) {
                requests.capped[index] = true;
                return;
            }
            for (const auto tile : tilesIn(extent, zoom)) {
                if (inside(tile) && admitsDownload(source, tile)) accepted.insert(sourceTile(source, tile));
            }
            selected.merge(accepted);
        };
        if (source == Source::usgs) {
            collect(detail);
            if (detail != usgsDetailZoom && !selected.empty()) collect(usgsDetailZoom);
        } else {
            collect(std::max(detail, minimumSourceZoom(source)));
        }
        requests.tiles[index].assign(selected.begin(), selected.end());
        sortByDistance(requests.tiles[index], center);
    }
    return requests;
}

} // namespace relief_loader_detail

bool relief_detail::verifyRawReliefRaster(const fs::path& path, ReliefProvider provider) {
    RawGridChecks checks;
    return checks.inspect(path, provider, path.extension() == ".nc", {}, {}).has_value();
}

std::optional<VerticalDatum> usgsCatalogueDatum(std::string_view response) {
    if (response.empty() || response.size() > maxUsgsDatumBytes) return std::nullopt;
    const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
    CPLJSONDocument document;
    if (!document.LoadMemory(reinterpret_cast<const GByte*>(response.data()), static_cast<int>(response.size()))) {
        return std::nullopt;
    }
    const auto root = document.GetRoot();
    if (root.GetType() != CPLJSONObject::Type::Object || root.GetObj("error").IsValid()) return std::nullopt;
    std::set<std::string, std::less<>> datums;
    const auto addDatum = [&](const CPLJSONObject& entry) {
        const auto field = entry.GetObj("VerticalDatum");
        if (field.GetType() != CPLJSONObject::Type::String) return false;
        const auto name = field.ToString();
        const auto first = name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos) return false;
        datums.emplace(name.substr(first, name.find_last_not_of(" \t\r\n") + 1 - first));
        return true;
    };
    if (root.GetObj("features").IsValid()) {
        for (const auto& feature : root.GetArray("features")) {
            if (!addDatum(feature.GetObj("attributes"))) return std::nullopt;
        }
    } else {
        // Existing sidecars may store a single datum directly.
        addDatum(root);
    }
    if (datums.empty()) return std::nullopt;
    if (std::ranges::all_of(datums, [](const std::string& name) {
            return name.find("NAVD 88") != std::string::npos || name.find("NAVD88") != std::string::npos;
        })) {
        return VerticalDatum::navd88();
    }
    std::string names;
    for (const auto& name : datums) names += (names.empty() ? "" : ", ") + name;
    return VerticalDatum::unknown("3DEP " + names);
}

Bounds reliefTileBounds(ReliefTile tile) {
    const double span = worldWidth / (1 << tile.zoom);
    const double west = tile.x * span - worldWidth * 0.5;
    const double north = worldWidth * 0.5 - tile.y * span;
    return {west, north - span, west + span, north};
}

ReliefSelection selectReliefTiles(View view, Point logicalSize, unsigned prefetchNm) {
    if (!(view.metersPerPixel > 0) || !std::isfinite(view.metersPerPixel)) return {};
    auto centered = view;
    centered.center = {};
    const auto relative = viewportBounds(centered, displayedSize(view, logicalSize), 1);
    const auto zoom = reliefZoom(view.metersPerPixel, [&](int level) { return maximumTileCount(relative, level); });
    const Bounds footprint{relative.west + view.center.x, relative.south + view.center.y,
                           relative.east + view.center.x, relative.north + view.center.y};

    ReliefSelection selection{tilesIn(footprint, zoom), {}};
    const Point center{view.center.x / metersPerDegree, latitude(view.center.y)};
    sortByDistance(selection.visible, center);
    std::ranges::stable_sort(selection.visible, {}, [&](ReliefTile tile) {
        return screenDistance(view, reliefTileBounds(tile));
    });
    if (prefetchNm == 0) return selection;

    const double angularRadius = prefetchNm * 1852.0 / earthRadius;
    const auto nearby = prefetchExtent(view.center, angularRadius);
    const auto limit = 1 - std::cos(angularRadius);
    const std::set<ReliefTile> visible(selection.visible.begin(), selection.visible.end());
    const auto eligible = [&](ReliefTile tile) {
        return !visible.contains(tile) && distanceRank(tile, center) <= limit;
    };

    // Keep a small ring at the present resolution for the next pan. Use
    // coarser tiles for the full radius so a detailed harbour view does not
    // produce hundreds of background requests.
    const double span = worldWidth / (1 << zoom);
    const Bounds ring{std::max(nearby.west, footprint.west - span),
                      std::max(nearby.south, footprint.south - span),
                      std::min(nearby.east, footprint.east + span),
                      std::min(nearby.north, footprint.north + span)};
    selection.nearby = tilesIn(ring, zoom);
    std::erase_if(selection.nearby, [&](ReliefTile tile) { return !eligible(tile); });
    sortByDistance(selection.nearby, center);
    if (selection.nearby.size() > 8) selection.nearby.resize(8);

    int coarse = std::min(zoom, 7);
    while (coarse > 1 && tileRange(nearby, coarse).count() > maxVisible) --coarse;
    for (const auto tile : tilesIn(nearby, coarse)) {
        if (eligible(tile) && std::ranges::find(selection.nearby, tile) == selection.nearby.end()) {
            selection.nearby.push_back(tile);
        }
    }
    sortByDistance(selection.nearby, center);
    return selection;
}

} // namespace chart
