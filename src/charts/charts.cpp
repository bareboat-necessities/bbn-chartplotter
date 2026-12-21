/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/loading/detail.hpp"

namespace chart {

fs::path defaultCacheDirectory() {
#ifdef _WIN32
    if (const char* local = std::getenv("LOCALAPPDATA"); local && *local)
        return fs::path(local) / "bbn-chartplotter" / "cache";
#endif
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && fs::path(xdg).is_absolute()) {
        return fs::path(xdg) / "chartplotter";
    }
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return fs::path(home) / ".cache" / "chartplotter";
    }
    throw std::runtime_error("Set HOME or provide --cache-dir");
}

void streamCharts(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                  const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                  WorkerPool* pool) {
    std::optional<WorkerPool> owned;
    if (!pool) pool = &owned.emplace(defaultWorkerCount(), sources.resources);
    ChartLoader loader(*pool, sources.meshRequest.metadataOnly ? ChartLoader::Purpose::preparation
                                                              : ChartLoader::Purpose::display);
    loader.stream(sources, [&](Chart chart) {
        if (chart.managedMemory) chart.managedMemory->reclassify(ResourceKind::decodedChart);
        onChart(std::move(chart));
    }, onProgress, stop);
}

ChartLoader::ChartLoader(WorkerPool& pool, Purpose purpose) : impl_(std::make_unique<Impl>(pool, purpose)) {}

ChartLoader::~ChartLoader() = default;

void ChartLoader::reusePortrayal(const ChartLoader& prepared) {
    if (!impl_->compiler && prepared.impl_->compiler && impl_->purpose == prepared.impl_->purpose) {
        impl_->sharedPortrayal = prepared.impl_->compiler->vectorPortrayal();
    }
}

bool ChartLoader::isCurrentGeneration(const Chart& chart) const {
    if (!impl_->compiler || !chart.generation) return false;
    const auto& version = chart.generation->version();
    const auto& cache = impl_->compiler->cacheDirectory();
    const auto matches = [&](std::string_view identity) {
        const auto head = impl_->compiler->inventory().active("installed", identity, false);
        return head && DatasetVersionRef{datasetSourceRecord(cache, portablePathText(head->cell.source)),
            head->cell.provider == ChartProvider::noaa ? std::string{} : head->cell.member, head->cell.fingerprint} == version;
    };
    // A local chart's key and version both name its source's cache record.
    return matches(chart.id()) || matches(recordInventoryKey(version.source, version.member));
}

} // namespace chart
