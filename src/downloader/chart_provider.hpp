/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_inventory.hpp"
#include "charts/inventory_values.hpp"
#include "charts/chart_viewport.hpp"
#include "cache/freshness.hpp"

#include <array>
#include <map>
#include <memory>
#include <unordered_map>

namespace chart {

enum class OseaRegion { europe, australia, japan };
inline constexpr std::array oseaRegions{OseaRegion::europe, OseaRegion::australia, OseaRegion::japan};

enum class ProductProfile { marineS57, inlandEnc24, rasterBsb, osea, cm93 };
enum class DeliveryProtection { none, s63 };
enum class PackageSource { provider, brazilSnapshot, brazilBlocks, cachedArchive };

struct OseaSlice;

struct ProviderCell {
    std::string cell, edition, update, issueDate, title;
    InventoryProducer producer;
    std::string packageId, packageUrl, packageVersion;
    std::uint64_t packageBytes{};
    std::vector<Bounds> coverage;
    std::uint32_t compilationScale{}, usage{};
    ChartProvider provider{ChartProvider::usace};
    PackageSource packageSource{PackageSource::provider};
    std::shared_ptr<const OseaSlice> osea{};

    [[nodiscard]] std::string id() const;
    // Always use these for reads. OSEA keeps one immutable descriptor per
    // pack and stores the independently versioned tile digest in its slice.
    [[nodiscard]] const std::string& archiveId() const;
    [[nodiscard]] const std::string& downloadUrl() const;
    [[nodiscard]] std::uint64_t downloadBytes() const;
    [[nodiscard]] std::string version() const;
    // The version once every advertised layer is in place. Prepared packs
    // carry it without the separate files that version() looks for.
    [[nodiscard]] std::string completeVersion() const;
    [[nodiscard]] bool installedOnly() const {
        return packageSource == PackageSource::provider && downloadUrl().empty();
    }
    [[nodiscard]] bool snapshotOnly() const {
        return packageSource == PackageSource::brazilSnapshot || packageSource == PackageSource::brazilBlocks;
    }
    [[nodiscard]] std::filesystem::path sourcePath(const std::filesystem::path& cache) const;
    [[nodiscard]] ChartInventoryCell inventoryCell(const std::filesystem::path& cache) const;
};

struct ProviderDescriptor {
    ChartProvider provider;
    std::string_view id, product, title, producer, terms, catalogUrl;
    ProductProfile profile;
    DeliveryProtection protection;
    std::uint64_t catalogLimit, transferLimit;
    unsigned perOrigin;
    std::vector<ProviderCell> (*readCatalogue)(const std::filesystem::path&, std::stop_token);
    std::string_view catalogueFile{"catalog-v1.xml"};
    std::string_view archiveExtension{".zip"};
    bool (*overlapsCoverageHint)(Bounds){};

    [[nodiscard]] bool hasCatalogue() const { return readCatalogue || provider == ChartProvider::brasil; }
};

using ProviderCatalogue = std::unordered_map<std::string, ProviderCell>;

struct CachedEncSources {
    // Keyed by loader identity. The path refers to the archive, or to the
    // active generation manifest when it is the only copy still on disk.
    std::map<std::string, std::filesystem::path, std::less<>> archives;
    std::shared_ptr<const ProviderCatalogue> providerCatalogue;
    std::vector<std::string> errors;
};

inline constexpr std::array activeChartProviders{ChartProvider::noaa, ChartProvider::usace,
    ChartProvider::elwis, ChartProvider::brasil, ChartProvider::peru, ChartProvider::openseamap, ChartProvider::cm93};
// CM93 joins them once cells were imported.
inline constexpr std::array automaticChartProviders{ChartProvider::usace, ChartProvider::elwis,
    ChartProvider::brasil, ChartProvider::peru, ChartProvider::openseamap};

[[nodiscard]] constexpr bool isInlandProvider(ChartProvider provider) {
    return provider == ChartProvider::usace || provider == ChartProvider::elwis;
}

[[nodiscard]] inline bool isCommunityChart(std::string_view id) {
    return id.starts_with("openseamap:");
}

// Old commercial data that the user imported. It is never downloaded, and
// official charts of the same usage band go first.
[[nodiscard]] inline bool isLegacyChart(std::string_view id) {
    return id.starts_with("cm93:");
}

// Use a generalized waterway network instead of a country full of river meshes.
// A large display can fit an entire country even in the General band.
[[nodiscard]] bool usesInlandOverview(const ChartViewport& viewport);
[[nodiscard]] std::map<std::string, std::filesystem::path, std::less<>> cachedProviderPackages(
    const std::filesystem::path& cache, ChartProvider provider, std::stop_token stop);

void appendViewportCells(std::vector<ChartInventoryCell>& cells, const ProviderCatalogue& catalogue,
                         const std::filesystem::path& cache, const ChartViewport& viewport,
                         ChartProviderSelection providers = {});

[[nodiscard]] constexpr bool isRasterProvider(ChartProvider provider) {
    return provider == ChartProvider::brasil || provider == ChartProvider::peru;
}

[[nodiscard]] const ProviderDescriptor& chartProvider(ChartProvider provider);
[[nodiscard]] std::optional<ChartProvider> chartProviderById(std::string_view id);
[[nodiscard]] bool providerCoverageIntersects(Bounds footprint, Bounds view);
[[nodiscard]] std::vector<ChartProvider> chartProvidersForView(std::span<const ChartProvider> enabled,
                                                             const ChartViewport& viewport);
[[nodiscard]] std::filesystem::path providerPackagePath(const std::filesystem::path& cache,
                                                        const ProviderCell& cell);
// Provider identities are not necessarily legal filesystem names.
[[nodiscard]] std::filesystem::path providerCellLockPath(const std::filesystem::path& package,
                                                         const ProviderCell& cell);
// Each call returns a fresh map. Merge its nodes before sharing the immutable snapshot.
[[nodiscard]] std::shared_ptr<ProviderCatalogue> openProviderCatalogue(
    ChartProvider provider, const std::filesystem::path& cache, RefreshPolicy policy, bool offline,
    std::stop_token stop, const ResourceManager* resources = nullptr);
[[nodiscard]] std::shared_ptr<ProviderCatalogue> openOseaRegions(
    const std::filesystem::path& cache, RefreshPolicy policy, bool offline, std::stop_token stop,
    const ResourceManager* resources, const ProviderCatalogue* previous = nullptr);
// Keep the publisher catalogue in the normal cache without indexing installed datasets.
[[nodiscard]] std::shared_ptr<ProviderCatalogue> openProviderDownloadCatalogue(
    ChartProvider provider, const std::filesystem::path& cache, RefreshPolicy policy, bool offline,
    std::stop_token stop, const ResourceManager* resources = nullptr);
[[nodiscard]] std::shared_ptr<ProviderCatalogue> openInstalledBrazilRasterCatalogue(
    const std::filesystem::path& cache, std::stop_token stop = {});
[[nodiscard]] ProviderDescriptor oseaProvider(OseaRegion region);
[[nodiscard]] std::filesystem::path oseaCataloguePath(const std::filesystem::path& cache, OseaRegion region);
[[nodiscard]] std::shared_ptr<ProviderCatalogue> openOseaRegion(
    OseaRegion region, const std::filesystem::path& cache, RefreshPolicy policy, bool offline,
    std::stop_token stop, const ResourceManager* resources);
[[nodiscard]] std::filesystem::path providerCataloguePath(const std::filesystem::path& cache, ChartProvider provider);

// Makes the catalogue file of an imported provider known to the chart inventory.
void indexProviderCatalogue(ChartProvider provider, const std::filesystem::path& cache, std::stop_token stop);

// Discover local archives and installed generations without opening any network sources.
// Charts opened from local files belong to no provider and are optional.
[[nodiscard]] CachedEncSources discoverCachedEncSources(const std::filesystem::path& cache, bool includeNoaa,
    std::span<const ChartProvider> providers, std::shared_ptr<const ProviderCatalogue> current,
    std::stop_token stop, const ResourceManager* resources = nullptr, bool includeLocal = true);

} // namespace chart
