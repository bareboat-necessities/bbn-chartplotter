/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/long_path.hpp"
#include "charts/cached_coverage.hpp"
#include "charts/pack_inventory.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/chart_provider.hpp"
#include "downloader/osea_catalog.hpp"
#include "noaa/noaa_catalog.hpp"
#include "noaa/noaa_cell.hpp"
#include "raster/brazil_chart_inputs.hpp"

#include <ogrsf_frmts.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <set>
#include <stdexcept>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr Bounds world{-180, -90, 180, 90};

bool regularFile(const fs::path& path) {
    std::error_code error;
    return fs::is_regular_file(path, error);
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Cached chart coverage canceled");
}

bool drawableBounds(Bounds bounds) {
    return bounds.valid() && bounds.west < bounds.east && bounds.south < bounds.north &&
        bounds.east - bounds.west <= 360 && bounds.south >= -90 && bounds.north <= 90;
}

// Clip each stroke, preserving gaps where a ring leaves the view. Avoid
// creating a rectangle along the clipping boundary itself.
std::optional<std::pair<GeoPoint, GeoPoint>> clip(GeoPoint a, GeoPoint b, Bounds area) {
    const auto origin = toProjected(a);
    const auto end = toProjected(b);
    const auto southwest = mercator(area.west, area.south);
    const auto northeast = mercator(area.east, area.north);
    double first = 0, last = 1;
    const auto constrain = [&](double low, double high, double origin, double delta) {
        if (delta == 0) return origin >= low && origin <= high;
        double enter = (low - origin) / delta, exit = (high - origin) / delta;
        if (enter > exit) std::swap(enter, exit);
        first = std::max(first, enter);
        last = std::min(last, exit);
        return first < last;
    };
    const double dx = end.x - origin.x, dy = end.y - origin.y;
    if (!constrain(southwest.x, northeast.x, origin.x, dx) ||
        !constrain(southwest.y, northeast.y, origin.y, dy)) return {};
    const auto geographic = [&](double position) {
        return GeoPoint{(origin.x + dx * position) / metersPerDegree,
                        toGeographic({0, origin.y + dy * position}).latitude};
    };
    return std::pair{first == 0 ? a : geographic(first), last == 1 ? b : geographic(last)};
}

class Outlines {
public:
    explicit Outlines(std::optional<Bounds> footprint) : area_(footprint.value_or(world)), overview_(!footprint) {}

    void extent(Bounds bounds) {
        if (!drawableBounds(bounds) || !providerCoverageIntersects(bounds, area_)) return;
        path({{bounds.west, bounds.south}, {bounds.east, bounds.south}, {bounds.east, bounds.north},
              {bounds.west, bounds.north}, {bounds.west, bounds.south}});
    }

    void revision(const InventoryRevision& revision, const OGRGeometry* region = nullptr) {
        const bool exact = std::ranges::any_of(revision.polygons, [](const auto& part) { return !part.exclusion; });
        if (!exact) {
            for (const auto bounds : revision.cell.coverage) {
                if (!region) {
                    extent(bounds);
                } else if (drawableBounds(bounds) && providerCoverageIntersects(bounds, area_)) {
                    OGRLinearRing edge;
                    edge.addPoint(bounds.west, bounds.south);
                    edge.addPoint(bounds.east, bounds.south);
                    edge.addPoint(bounds.east, bounds.north);
                    edge.addPoint(bounds.west, bounds.north);
                    edge.closeRings();
                    OGRPolygon box;
                    box.addRing(&edge);
                    outline(box, region);
                }
            }
            return;
        }
        for (const auto& part : revision.polygons) {
            if (!providerCoverageIntersects(part.envelope, area_)) continue;
            OGRGeometry* raw{};
            if (OGRGeometryFactory::createFromWkb(part.wkb.data(), nullptr, &raw, part.wkb.size(),
                    wkbVariantIso) != OGRERR_NONE) continue;
            const std::unique_ptr<OGRGeometry, decltype(&OGRGeometryFactory::destroyGeometry)> geometry(
                raw, OGRGeometryFactory::destroyGeometry);
            outline(*geometry, region);
        }
    }

    CoveragePaths paths;

private:
    void outline(const OGRGeometry& geometry, const OGRGeometry* region = nullptr) {
        if (region) {
            const OGRGeometryUniquePtr part(geometry.Intersection(region));
            if (part) outline(*part);
            return;
        }
        const auto type = wkbFlatten(geometry.getGeometryType());
        if (type == wkbPolygon) {
            const auto& polygon = *geometry.toPolygon();
            ring(polygon.getExteriorRing());
            for (int i = 0; i < polygon.getNumInteriorRings(); ++i) ring(polygon.getInteriorRing(i));
        } else if (type == wkbMultiPolygon || type == wkbGeometryCollection) {
            for (const auto* part : *geometry.toGeometryCollection()) outline(*part);
        }
    }

    void ring(const OGRLinearRing* ring) {
        if (!ring || ring->getNumPoints() < 4) return;
        std::vector<GeoPoint> points;
        points.reserve(ring->getNumPoints());
        for (int i = 0; i < ring->getNumPoints(); ++i) points.push_back({ring->getX(i), ring->getY(i)});
        path(std::move(points));
    }

    void path(std::vector<GeoPoint> points) {
        Bounds bounds;
        for (const auto point : points) {
            if (!std::isfinite(point.longitude) || !std::isfinite(point.latitude)) return;
            bounds.include({point.longitude, point.latitude});
        }
        if (!drawableBounds(bounds)) return;
        // Long coverage rings can contain survey-level detail. Retain corners
        // farther apart than a small fraction of a world-overview pixel.
        if (overview_ && points.size() > 64) {
            std::vector<GeoPoint> reduced{points.front()};
            for (const auto point : std::span{points}.subspan(1, points.size() - 2)) {
                const auto last = reduced.back();
                if (std::hypot(point.longitude - last.longitude, point.latitude - last.latitude) >= 0.02) {
                    reduced.push_back(point);
                }
            }
            reduced.push_back(points.back());
            if (reduced.size() >= 4) points = std::move(reduced);
        }
        const double alignment = 360 * std::round((area_.center().x - bounds.center().x) / 360);
        if (alignment == 0 && area_.contains(bounds)) {
            paths.push_back(std::move(points));
            return;
        }
        for (const double shift : {alignment - 360, alignment, alignment + 360}) {
            if (!area_.intersects({bounds.west + shift, bounds.south, bounds.east + shift, bounds.north})) continue;
            std::vector<GeoPoint> open;
            const auto flush = [&] {
                if (!open.empty()) paths.push_back(std::exchange(open, {}));
            };
            for (std::size_t i = 1; i < points.size(); ++i) {
                auto a = points[i - 1], b = points[i];
                a.longitude += shift;
                b.longitude += shift;
                const auto segment = clip(a, b, area_);
                if (!segment) {
                    flush();
                    continue;
                }
                if (open.empty() || open.back() != segment->first) {
                    flush();
                    open.push_back(segment->first);
                }
                open.push_back(segment->second);
            }
            flush();
        }
    }

    const Bounds area_;
    const bool overview_;
};

bool installed(const fs::path& cache, const InventoryRevision& revision) {
    if (revision.status == InventoryStatus::withdrawn || revision.status == InventoryStatus::unavailable) return false;
    if (!revision.generationManifest.empty() && !revision.generationManifest.is_absolute() &&
        regularFile(platform::extendedPath(cache / revision.generationManifest))) return true;
    return !revision.cell.source.empty() && regularFile(revision.cell.source);
}

} // namespace

CoveragePaths cachedChartCoverage(const fs::path& cache, std::optional<Bounds> footprint,
                                  std::stop_token stop, const ResourceManager* resources,
                                  ChartProviderSelection providers) {
    Outlines outlines(footprint);
    std::set<std::string, std::less<>> described;
    const auto read = [&](std::string_view name, const auto& sources) {
        checkStop(stop);
        try {
            sources();
        } catch (const std::exception& error) {
            checkStop(stop);
            std::clog << "Cached chart coverage (" << name << "): " << error.what() << '\n';
        }
    };
    const auto database = cache / "chart-inventory.sqlite";
    if (regularFile(database)) read("installed", [&] {
        for (const auto& revision : InventoryStore(database).candidates("installed", footprint.value_or(world))) {
            checkStop(stop);
            if (std::ranges::find(activeChartProviders, revision.cell.provider) == activeChartProviders.end() ||
                !providers.contains(revision.cell.provider) || !installed(cache, revision)) continue;
            outlines.revision(revision);
            described.insert(revision.identity);
        }
    });
    const auto roots = chartPackRoots();
    for (const auto& root : roots) read("prepared packs", [&] {
        if (packRegionMask(root)) return;
        for (const auto& revision : packInventory(root)->candidates("installed", footprint.value_or(world))) {
            checkStop(stop);
            if (!providers.contains(revision.cell.provider) || described.contains(revision.identity) ||
                !installed(root, revision)) continue;
            outlines.revision(revision);
            described.insert(revision.identity);
        }
    });
    if (providers.contains(ChartProvider::noaa)) read("NOAA", [&] {
        for (const auto& revision : cachedNoaaChartFootprints(cache, stop)) {
            if (described.insert(revision.identity).second && revision.status != InventoryStatus::withdrawn) {
                outlines.revision(revision);
            }
        }
    });
    // An explicit NOAA cell download need not have fetched the publisher's
    // catalogue. Discover the footprints of the remaining archive sources.
    if (providers.contains(ChartProvider::noaa)) read("NOAA archives", [&] {
        std::vector<fs::path> unmatched;
        std::error_code error;
        for (fs::directory_iterator entry(cache / "noaa", error), end; !error && entry != end; entry.increment(error)) {
            checkStop(stop);
            const auto& path = entry->path();
            if (path.extension() != ".zip" || !regularFile(path)) continue;
            const auto cell = path.stem().string();
            try {
                if (!described.contains(cell) && normalizeNoaaCell(cell) == cell) unmatched.push_back(path);
            } catch (const std::runtime_error&) {
                // The name belongs to another file in the NOAA directory.
            }
        }
        if (unmatched.empty()) return;
        for (const auto& cell : discoverLocalChartInventory(unmatched, cache, stop, resources).cells) {
            checkStop(stop);
            for (const auto bounds : cell.coverage) outlines.extent(bounds);
        }
    });
    for (const auto provider : activeChartProviders) {
        if (provider == ChartProvider::noaa || !providers.contains(provider)) continue;
        const auto& descriptor = chartProvider(provider);
        const auto packages = cache / "providers" / descriptor.id / "packages";
        std::error_code error;
        if (fs::is_empty(packages, error) || error) continue;
        read(descriptor.id, [&] {
            const auto catalogue = provider == ChartProvider::peru
                ? openProviderCatalogue(provider, cache, {}, /*offline=*/true, stop, resources)
                : openProviderDownloadCatalogue(provider, cache, {}, /*offline=*/true, stop, resources);
            for (const auto& [id, cell] : *catalogue) {
                checkStop(stop);
                if (described.contains(id)) continue;
                const auto pack = providerPackagePath(cache, cell);
                if (cell.osea ? !cachedOseaSource(pack, *cell.osea, stop) : !regularFile(pack)) continue;
                described.insert(id);
                for (const auto bounds : cell.coverage) outlines.extent(bounds);
            }
        });
    }
    if (providers.contains(ChartProvider::brasil)) read("Brazil snapshot", [&] {
        const BrazilRasterAvailability local(cache);
        if (!local.any()) return;
        ProviderCatalogue snapshot;
        addBrazilRasterSnapshotCoverage(snapshot, &local);
        for (const auto& [id, cell] : snapshot) {
            checkStop(stop);
            if (described.contains(id)) continue;
            for (const auto bounds : cell.coverage) outlines.extent(bounds);
        }
    });
    // Independent cached copies take precedence. Shared OSEA cells contribute
    // one clipped portion per installed region, even with identical chart IDs.
    if (providers.contains(ChartProvider::openseamap)) {
        for (const auto& root : roots) read("regional packs", [&] {
            const auto mask = packRegionMask(root);
            if (!mask) return;
            const OGRGeometryUniquePtr region(OGRGeometryFactory::createFromGeoJson(mask->c_str()));
            if (!region) throw std::runtime_error("Invalid chart pack coverage");
            for (const auto& revision : packInventory(root)->candidates(
                     "installed", footprint.value_or(world), ChartProvider::openseamap)) {
                checkStop(stop);
                if (!described.contains(revision.identity) && installed(root, revision))
                    outlines.revision(revision, region.get());
            }
        });
    }
    return std::move(outlines.paths);
}

} // namespace chart
