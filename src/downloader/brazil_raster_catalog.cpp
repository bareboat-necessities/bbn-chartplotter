/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "downloader/brazil_raster_catalog.hpp"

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

} // namespace

bool brazilRasterCoverageIntersects(Bounds view) {
    const auto intersects = [&](const auto& entry) {
        return providerCoverageIntersects(entry.bounds, view);
    };
    return std::ranges::any_of(snapshotFootprints, intersects);
}

void addBrazilRasterSnapshotCoverage(ProviderCatalogue& catalogue) {
    for (auto first = std::begin(snapshotFootprints); first != std::end(snapshotFootprints);) {
        const auto last = std::ranges::upper_bound(first, std::end(snapshotFootprints), first->cell, {}, &Footprint::cell);
        const auto id = "brasil:" + std::string(first->cell);
        const auto [entry, inserted] = catalogue.try_emplace(id);
        auto& cell = entry->second;
        if (inserted) {
            cell.provider = ChartProvider::brasil;
            cell.cell = first->cell;
            cell.packageId = cell.cell;
            cell.producer = ChartProducer::brazil;
            cell.snapshotOnly = true;
        }
        if (cell.coverage.empty()) {
            for (auto footprint = first; footprint != last; ++footprint) {
                cell.coverage.push_back(footprint->bounds);
                cell.compilationScale = std::max(cell.compilationScale, footprint->scale);
            }
        }
        first = last;
    }
}

} // namespace chart
