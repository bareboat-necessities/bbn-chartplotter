/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/brazil_raster_catalog.hpp"
#include "raster/brazil_chart_inputs.hpp"

#include <algorithm>

namespace chart {
namespace {

struct Footprint {
    std::string_view cell;
    Bounds bounds;
    std::uint32_t scale;
};

constexpr Footprint snapshotFootprints[] = {
#include "raster/brazil_snapshot_coverage.inc"
};

constexpr Footprint cachedFootprints[] = {
#include "brazil_cached_coverage.inc"
};

void addSheet(ProviderCatalogue& catalogue, std::string_view number, PackageSource source,
              std::span<const Footprint> footprints) {
    const auto [entry, inserted] = catalogue.try_emplace("brasil:" + std::string(number));
    auto& cell = entry->second;
    if (inserted) {
        cell.provider = ChartProvider::brasil;
        cell.cell = number;
        cell.packageId = cell.cell;
        cell.producer = ChartProducer::brazil;
        cell.packageSource = source;
    }
    if (cell.coverage.empty()) {
        for (const auto& footprint : footprints) {
            cell.coverage.push_back(footprint.bounds);
            cell.compilationScale = std::max(cell.compilationScale, footprint.scale);
        }
    }
}

} // namespace

bool brazilRasterCoverageIntersects(Bounds view) {
    const auto intersects = [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    };
    return std::ranges::any_of(snapshotFootprints, intersects);
}

void addBrazilRasterSnapshotCoverage(ProviderCatalogue& catalogue, const BrazilRasterAvailability* local) {
    const auto source = local && !local->full() ? PackageSource::brazilBlocks : PackageSource::brazilSnapshot;
    for (auto first = std::begin(snapshotFootprints); first != std::end(snapshotFootprints);) {
        const auto last = std::ranges::upper_bound(first, std::end(snapshotFootprints), first->cell, {}, &Footprint::cell);
        if (!local || local->contains(first->cell)) addSheet(catalogue, first->cell, source, {first, last});
        first = last;
    }
}

void addCachedBrazilRasterPackage(ProviderCatalogue& catalogue, const std::string& number) {
    // A ZIP can predate both the snapshot and the installed inventory.
    // Unmapped numbers remain usable by explicit ID, as with folder imports.
    const auto indexed = std::ranges::equal_range(snapshotFootprints, number, {}, &Footprint::cell);
    if (!indexed.empty()) {
        addSheet(catalogue, number, PackageSource::cachedArchive, indexed);
    } else {
        addSheet(catalogue, number, PackageSource::cachedArchive,
                 std::ranges::equal_range(cachedFootprints, number, {}, &Footprint::cell));
    }
}

} // namespace chart
