/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/pack_roots.hpp"
#include "facade/runtime/background/detail.hpp"

namespace chart {

namespace background_detail {

void ProviderInventory::selectProviders(ChartProviderSelection next) {
    selection = next;
    sources.enableNoaa = next.contains(ChartProvider::noaa);
    sources.providers.clear();
    for (const auto provider : activeChartProviders) {
        if (provider != ChartProvider::noaa && next.contains(provider)) sources.providers.push_back(provider);
    }
}

void ProviderInventory::refreshProviders(std::vector<ChartProvider> providers, std::stop_token token) {
    const auto current = packGeneration();
    if (packRevision != current) {
        providerPoll.clear();
        packRevision = current;
    }
    const auto now = Clock::now();
    std::erase_if(providers, [&](auto provider) {
        const auto checked = providerPoll.find(provider);
        return checked != providerPoll.end() && (sources.offline || now < checked->second);
    });
    if (providers.empty()) return;
    auto catalogues = loadProviderCatalogues(sources, providers, token);
    if (token.stop_requested()) return;
    if (sources.providerCatalogue != catalogues &&
        std::ranges::find(providers, ChartProvider::openseamap) != providers.end()) ++oseaRevision;
    sources.providerCatalogue = std::move(catalogues);
    if (!sources.offline && std::ranges::find(providers, ChartProvider::peru) != providers.end()) {
        peruHints = peruRasterHints(*sources.providerCatalogue);
    }
    for (const auto provider : providers) providerPoll[provider] = now + std::chrono::minutes(1);
}

void ProviderInventory::indexLocal() {
    sources.localCells.clear();
    localById.clear();
    for (const auto& cell : inventory.cells) localById.emplace(cell.id(), &cell);
}

NoaaViewSelection ProviderInventory::select(const NoaaViewport& viewport, bool checkRefresh, std::stop_token token,
                         NoaaMotion motion, const std::vector<std::string>& unavailable) {
    const auto regional = chartProvidersForView(sources.providers, viewport);
    if (checkRefresh) refreshProviders(regional, token);
    if (token.stop_requested()) return NoaaViewSelection{};
    const bool includeNoaa = selection.contains(ChartProvider::noaa) && noaaCatalogueForView(sources, regional);
    const auto combined = withRemoteInventory(sources, inventory.cells, viewport, selection, &viewportIndex);
    const auto selectCells = [&](bool refresh) {
        return chartCellsForViewportAndNearby(viewport, combined, sources.cacheDirectory, includeNoaa,
                                              refresh, sources.offline, token, sources.prefetchNm, motion, unavailable);
    };
    try {
        if (!checkRefresh || !includeNoaa) return selectCells(false);
        return withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh, sources.offline,
            token, selectCells, [&](std::string) {
                sources.refreshStatus("NOAA catalogue",
                    readRefreshStatus(sources.cacheDirectory / "noaa" / "catalog-v1.txt"));
            });
    } catch (const std::exception& failure) {
        if (combined.empty() || token.stop_requested()) throw;
        std::osyncstream(std::cerr) << "NOAA catalog: " << failure.what() << '\n';
        return chartCellsForViewportAndNearby(viewport, combined, sources.cacheDirectory, false,
                                              false, sources.offline, token, sources.prefetchNm, motion, unavailable);
    }
}

} // namespace background_detail

} // namespace chart
