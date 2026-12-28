/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "downloader/downloads.hpp"
#ifdef CHART_API_HAS_FEATURE_DATABASE
#include "cache/cache_paths.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/feature_store.hpp"
#include "charts/inventory_store.hpp"
#endif
#include "terrain/terrain_source.hpp"
#include "terrain/world_elevation_raster.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <gdal.h>
#include <array>
#include <exception>
#include <thread>
#include <iostream>
#include <stdexcept>

// In s101_chart_tests.cpp.
void testS101Charts(const std::filesystem::path& scratch);

int main(int argc, char** argv) {
    try {
        chart::platform::initializeRuntime();
        if (argc == 3 && std::string_view(argv[1]) == "--s101") {
            chart::registerGdalDrivers();
            if (!GDALGetDriverByName("S101")) throw std::runtime_error("The bundled GDAL has no S-101 driver");
            testS101Charts(argv[2]);
            return 0;
        }
        if (argc == 3 && std::string_view(argv[1]) == "--download-noaa") {
            const auto directory = std::filesystem::path(argv[2]);
            if (std::filesystem::exists(directory)) throw std::runtime_error("Expected absent download directory");
            std::cout << "Downloading NOAA Boston ENC into " << directory << std::endl;
            // Exercise the unscoped HTTP fallback from a worker, including
            // native thread exit. The chartplotter smoke test exercises the
            // explicitly scoped, reusable download connection cache.
            std::exception_ptr failure;
            std::filesystem::path archive;
            std::thread worker([&] {
                try {
                    archive = chart::downloadNoaaCell("US5BOSCD", directory, false, {});
                } catch (...) {
                    failure = std::current_exception();
                }
            });
            worker.join();
            if (failure) std::rethrow_exception(failure);
            if (std::filesystem::file_size(archive) < 1000) throw std::runtime_error("Missing NOAA archive");
            std::cout << "Downloaded and validated " << archive << " and joined download worker" << std::endl;
            return 0;
        }
#ifdef CHART_API_HAS_FEATURE_DATABASE
        if (argc == 3 && std::string_view(argv[1]) == "--verify-noaa-cache") {
            const auto cache = std::filesystem::path(argv[2]);
            const chart::InventoryStore inventory(cache / "chart-inventory.sqlite");
            const auto installed = inventory.active("installed", "US5BOSCD", false);
            if (!installed || installed->generationManifest.empty())
                throw std::runtime_error("Missing installed NOAA generation");
            const chart::FeatureStore features(cache / "features.sqlite", chart::FeatureStore::Mode::readOnly);
            const chart::DatasetVersionRef version{
                chart::datasetSourceRecord(cache, chart::portablePathText(installed->cell.source)), installed->cell.member,
                installed->cell.fingerprint};
            if (!features.containsManaged(version) || features.managedRecordOrders(version.fingerprint).size() != 1)
                throw std::runtime_error("NOAA inventory and feature index disagree on the unique source path");
            if (!features.metadata(version.source, version.member))
                throw std::runtime_error("NOAA feature rows are not visible under the published inventory head");
            std::cout << "Verified one indexed NOAA generation: " << version.source << std::endl;
            return 0;
        }
#endif
        if (argc != 1) return 1;
        chart::registerGdalDrivers();
        const auto grid = chart::packagedTerrainGrid();
        const auto root = chart::platform::executablePath().parent_path().parent_path();
        if (grid != root / "share/bbn-chartplotter/gebco-2026-medium.nc")
            throw std::runtime_error("Bundled grid not found beside executables");
        if (!CPLFindFile("gdal", "s57objectclasses.csv"))
            throw std::runtime_error("Bundled ENC definitions not found");
        chart::terrain::WorldElevationRaster raster(grid);
        std::array<float, 4> samples{};
        if (!raster.read(raster.columns / 2, raster.rows / 2, 2, 2, samples.data(), 2, {}) ||
            !raster.valid(samples[0]))
            throw std::runtime_error("Bundled elevation grid could not be read");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
