/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "terrain/terrain_source.hpp"
#include "terrain/world_elevation_raster.hpp"
#include "util/gdal_registration.hpp"

#include <cpl_conv.h>
#include <array>
#include <iostream>
#include <stdexcept>

int main() {
    try {
        chart::platform::initializeRuntime();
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
