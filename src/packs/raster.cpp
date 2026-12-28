// Copyright (c) 2026 Mikhail Grushinskiy
#include "packs/raster.hpp"

#include "cache/source_fingerprint.hpp"
#include "charts/charts.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/downloads.hpp"
#include "downloader/brazil_raster_catalog.hpp"
#include "downloader/peru_raster_catalog.hpp"
#include "raster/brazil_chart_import.hpp"
#include "raster/raster_generation.hpp"

#include "scheduler/resource_manager.hpp"

#include <map>
#include <ostream>
#include <stdexcept>

namespace chart_api::packs {
namespace chart = ::chart;
namespace {
using namespace chart;
namespace fs = std::filesystem;

void peru(const fs::path& cache, std::ostream& out, std::stop_token stop) {
    // Compare both live lists with the same verified spatial seeds used by
    // the interactive provider. Never run a URL or command from a manifest.
    const auto& descriptor = chartProvider(ChartProvider::peru);
    const auto national = providerCataloguePath(cache,ChartProvider::peru);
    const auto rivers = national.parent_path() / sehinavCatalogueFile;
    fs::create_directories(national.parent_path());
    downloadChartCatalogue(peruRasterCatalogueUrl,national,peruRasterCatalogueBytes,stop,national);
    downloadChartCatalogue(sehinavCatalogueUrl,rivers,peruRasterCatalogueBytes,stop,rivers);
    std::map<std::string, ProviderCell> sheets;
    for (const auto& cell : readPeruRasterCatalogue(national,stop)) sheets.emplace(cell.id(),cell);
    for (const auto& cell : readSehinavCatalogue(rivers,stop)) sheets.emplace(cell.id(),cell);
    for (const auto& cell : peruRasterSheets()) {
        if (!sheets.contains(cell.id()))
            throw std::runtime_error("Peru provider no longer lists supported sheet " + cell.id());
    }

    InventoryStore inventory(cache / "chart-inventory.sqlite");
    std::size_t index{};
    for (const auto& [id, cell] : sheets) {
        if (stop.stop_requested()) throw DownloadCanceled();
        out << id << " | " << ++index << '/' << sheets.size() << std::endl;
        const auto file = providerPackagePath(cache,cell);
        const auto previous = inventory.active("installed",id,false);
        if (!fs::is_regular_file(file)) {
            downloadChartPackage(cell.downloadUrl(),file,descriptor.transferLimit,[&](const fs::path& path) {
                validateRasterPackage(path,stop,nullptr);
            },stop,{},300,nullptr,{},true);
        } else {
            validateRasterPackage(file,stop,nullptr);
        }
        const auto key = fingerprintSources({file},stop,{},cache);
        // Headless installation validates panel samples and publishes its generation
        // without allocating viewport textures or changing BBN's display scaling.
        (void)loadRasterGeneration(cell,file,key,cache,inventory,previous,ChartMeshRequest{},true,
                                   0,nullptr,stop);
        const auto installed = inventory.active("installed",id,false);
        if (!installed || installed->generationManifest.empty() || installed->generationManifest.is_absolute())
            throw std::runtime_error("Missing prepared raster " + id);
        (void)loadPublishedRaster(*installed,cache,ChartMeshRequest{},true,0,nullptr,stop);
    }
}
} // namespace

void raster(const std::string& id, const std::filesystem::path& cache,
            std::ostream& out, std::stop_token stop) {
    if (stop.stop_requested()) throw chart::DownloadCanceled();
    chart::HttpFetchSession session;
    if (id == "brazil-raster") {
        out << "Brazil BSB/KAP snapshot " << chart::brazilRasterSnapshotDate << std::endl;
        // Leave room for the viewer and inventory. The 24 MiB temporary
        // budget selects the streaming 16 MiB XZ path, even on many-core hosts.
        const chart::ResourceManager budget({.temporaryBytes = 24ULL << 20});
        const auto result = chart::importBrazilRasterSnapshot(cache,out,&budget,stop,
            chart::BrazilSnapshotScope::indexed);
        chart::ProviderCatalogue indexed;
        chart::addBrazilRasterSnapshotCoverage(indexed);
        if (result.rejected || indexed.empty() || result.imported + result.retained != indexed.size())
            throw std::runtime_error("Incomplete Brazil raster snapshot");
        chart::InventoryStore inventory(cache / "chart-inventory.sqlite");
        for (const auto& [identity, cell] : indexed) {
            if (stop.stop_requested()) throw chart::DownloadCanceled();
            const auto active = inventory.active("installed",identity,false);
            if (!active || !chart::isImportedBrazilRaster(*active))
                throw std::runtime_error("Missing indexed Brazil raster " + identity);
            (void)chart::loadPublishedRaster(*active,cache,chart::ChartMeshRequest{},true,0,&budget,stop);
        }
        // Only the private pack staging tree is ours. Retain the snapshot on
        // interrupted imports and leave ordinary provider caches untouched.
        if (stop.stop_requested()) throw chart::DownloadCanceled();
        fs::remove(chart::brazilRasterSnapshotPath(cache));
        out << "Verified " << indexed.size() << " indexed Brazil charts\n";
    } else if (id == "peru-raster") {
        peru(cache,out,stop);
    } else {
        throw std::invalid_argument("Unknown virtual pack");
    }
    if (stop.stop_requested()) throw chart::DownloadCanceled();
}
} // namespace chart_api::packs
