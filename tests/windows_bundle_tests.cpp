/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "downloader/downloads.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/world_elevation_raster.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <array>
#include <exception>
#include <thread>
#include <iostream>
#include <stdexcept>

int main(int argc, char** argv) {
    try {
        chart::platform::initializeRuntime();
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
        if (argc != 1) return 1;
        chart::registerGdalDrivers();
        const auto grid = chart::packagedTerrainGrid();
        const auto root = chart::platform::executablePath().parent_path().parent_path();
        if (grid != root / "share/bbn-chartplotter/gebco-2026-coarse.nc")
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
