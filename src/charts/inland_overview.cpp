/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/inland_overview.hpp"
#include "downloader/chart_provider.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/feature_model_gdal.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iostream>
#include <set>

namespace chart {
namespace {

namespace fs = std::filesystem;
constexpr std::array inlandProviders{ChartProvider::elwis, ChartProvider::usace};

void appendLine(const OGRLineString& line, CoveragePaths& paths) {
    // About 110 m at the equator, well below a pixel at country scale.
    const std::unique_ptr<OGRGeometry> simple(line.getNumPoints() > 2 ? line.Simplify(0.001) : nullptr);
    const auto& source = simple && wkbFlatten(simple->getGeometryType()) == wkbLineString
        ? *simple->toLineString() : line;
    if (source.getNumPoints() < 2) return;
    std::vector<GeoPoint> path;
    path.reserve(source.getNumPoints());
    for (int i = 0; i < source.getNumPoints(); ++i) {
        const GeoPoint point{source.getX(i), source.getY(i)};
        if (!(std::abs(point.longitude) <= 180 && std::abs(point.latitude) <= 85)) return;
        if (path.empty() || path.back() != point) path.push_back(point);
    }
    if (path.size() > 1) paths.push_back(std::move(path));
}

void appendGeometry(const OGRGeometry& geometry, CoveragePaths& paths) {
    const auto type = wkbFlatten(geometry.getGeometryType());
    if (type == wkbLineString) {
        appendLine(*geometry.toLineString(), paths);
    } else if (type == wkbPolygon) {
        if (const auto* ring = geometry.toPolygon()->getExteriorRing()) appendLine(*ring, paths);
    } else if (type == wkbMultiLineString || type == wkbMultiPolygon) {
        for (const auto* part : *geometry.toGeometryCollection()) appendGeometry(*part, paths);
    }
}

} // namespace

ChartProviderSelection inlandOverviewProviders(const ChartViewport& viewport, ChartProviderSelection enabled) {
    ChartProviderSelection result{0};
    if (!usesInlandOverview(viewport)) return result;
    for (const auto provider : chartProvidersForView(inlandProviders, viewport)) {
        result.set(provider, enabled.contains(provider));
    }
    return result;
}

CoveragePaths inlandWaterways(GDALDataset& dataset, std::stop_token stop) {
    CoveragePaths paths;
    const auto read = [&](const char* name) {
        auto* layer = dataset.GetLayerByName(name);
        if (!layer) return;
        layer->ResetReading();
        while (!stop.stop_requested()) {
            const PortrayalRecord feature(layer->GetNextFeature(), OGRFeature::DestroyFeature);
            if (!feature) break;
            if (const auto* geometry = feature->GetGeometryRef()) appendGeometry(*geometry, paths);
        }
    };
    read("wtwaxs");
    if (paths.empty()) {
        read("RCRTCL");
        read("RECTRC");
    }
    // Some cells (e.g. the Hunte at Oldenburg) supply only banks.
    if (paths.empty()) {
        read("RIVERS");
        read("CANALS");
    }
    return paths;
}

InlandOverview::Update InlandOverview::refresh(const fs::path& cache, ChartProviderSelection providers,
        const ChartQuilt* quilt, bool force, std::stop_token stop, const ResourceManager* resources) {
    using namespace std::chrono_literals;
    // The base plus updates of some USACE cells need over 64 MiB. Use
    // the configured limits and reserve only one cell's estimate at a time.
    const auto budget = resources ? resources->snapshot().budget : ResourceBudgets{};
    auto limit = std::min(budget.temporaryBytes, budget.cpuBytes);
    if (budget.sharedBytes) limit = std::min(limit, budget.sharedBytes);
    const auto publish = std::chrono::steady_clock::now() + 250ms;
    // Bound both the retained network and each publication. The complete
    // German network currently needs under 1 MiB. Renderer admission is separate.
    constexpr std::size_t maxGeometryBytes = 4ULL << 20;
    std::size_t retained = 0;
    for (const auto& [path, package] : packages_) retained += package.geometryBytes;
    std::set<fs::path> installed;
    bool changed = force;
    bool processed = false;
    Update update;
    for (const auto provider : inlandProviders) {
        if (!providers.contains(provider)) continue;
        const auto prefix = std::string(chartProvider(provider).id) + ':';
        for (const auto& [name, path] : cachedProviderPackages(cache, provider, stop)) {
            if (stop.stop_requested()) return {};
            std::error_code error;
            const auto modified = fs::last_write_time(path, error);
            if (error) continue;
            const auto bytes = fs::file_size(path, error);
            if (error) continue;
            installed.insert(path);
            auto& package = packages_[path];
            if (package.modified != modified || package.bytes != bytes) {
                retained -= package.geometryBytes;
                package = {modified, bytes, {}};
                changed = true;
            }
            if (package.complete || update.more) continue;
            try {
                const CPLErrorHandlerPusher quiet(CPLQuietErrorHandler);
                bool deferred = false;
                for (const auto& base : listEncArchiveCells(path, stop, maxChartArchiveExpandedBytes, resources)) {
                    if (stop.stop_requested()) return {};
                    const auto id = prefix + base.stem().string();
                    if (package.cells.contains(id)) continue;
                    // Publish in batches, including partway through a large waterway ZIP.
                    if (processed && std::chrono::steady_clock::now() >= publish) {
                        update.more = true;
                        break;
                    }
                    const auto cost = stockS57Cost(base, limit, stop);
                    if (!cost) continue;
                    std::optional<ResourceReservation> memory;
                    if (resources) {
                        memory = resources->reserve(ResourceKind::preparation, *cost, stop, Priority::visibleChart, 0ms);
                        if (!memory) {
                            deferred = true;
                            continue;
                        }
                    }
                    processed = true;
                    try {
                        const auto dataset = openChartDataset(base, EncStandard::s57);
                        auto paths = inlandWaterways(*dataset, stop);
                        if (stop.stop_requested()) return {};
                        auto storage = paths.capacity() * sizeof(CoveragePaths::value_type);
                        for (const auto& line : paths) storage += line.capacity() * sizeof(GeoPoint);
                        if (storage > maxGeometryBytes - retained) {
                            std::clog << "Inland overview geometry limit reached for " << id << '\n';
                            continue;
                        }
                        package.cells.emplace(id, std::move(paths));
                        package.geometryBytes += storage;
                        retained += storage;
                        changed = true;
                    } catch (const std::runtime_error&) {
                        // A damaged cell must not hide its siblings in a shared archive.
                        package.cells.try_emplace(id);
                    }
                }
                package.complete = !deferred && !update.more;
                update.deferred |= deferred;
            } catch (const ResourcePressure&) {
                update.deferred = true;
            } catch (const std::runtime_error&) {
                if (stop.stop_requested()) return {};
                package.complete = true; // Revisit an invalid ZIP only after replacement.
            }
        }
    }
    if (std::erase_if(packages_, [&](const auto& entry) { return !installed.contains(entry.first); })) changed = true;
    if (changed) {
        auto& paths = update.paths.emplace();
        std::size_t lines = 0;
        for (const auto& [path, package] : packages_) {
            for (const auto& [id, geometry] : package.cells) lines += geometry.size();
        }
        paths.reserve(lines);
        for (const auto& [path, package] : packages_) {
            for (const auto& [id, lines] : package.cells) {
                if (quilt && (quilt->hidden.contains(id) || (quilt->single && id != quilt->reference))) continue;
                paths.insert(paths.end(), lines.begin(), lines.end());
            }
        }
    }
    return update;
}

} // namespace chart
