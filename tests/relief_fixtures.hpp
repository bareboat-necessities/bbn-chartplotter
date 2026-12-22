/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

// Small synthetic rasters shared by the terrain tests.

#include "relief/relief_loader.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace relief_fixtures {

inline constexpr float noElevation = -32768;

inline std::filesystem::path reliefPath(const std::filesystem::path& cache, chart::ReliefTile tile) {
    return cache / "relief-v1" / "etopo" / std::to_string(tile.zoom) / std::to_string(tile.x) /
           (std::to_string(tile.y) + ".tif");
}

// An ETOPO 2022 tile fixture. Its metadata names the EGM2008 heights that
// the loader requires before it admits ETOPO elevations.
inline void writeReliefTile(const std::filesystem::path& cache, chart::ReliefTile tile, bool useNetcdf = false,
                     float lift = 0, std::optional<std::filesystem::path> output = {}, bool etopoMetadata = true) {
    auto* driver = GetGDALDriverManager()->GetDriverByName(useNetcdf ? "MEM" : "GTiff");
    auto* netcdf = useNetcdf ? GetGDALDriverManager()->GetDriverByName("netCDF") : nullptr;
    if (!driver || (useNetcdf && !netcdf)) throw std::runtime_error("Relief fixture raster driver is unavailable");

    auto path = output.value_or(reliefPath(cache, tile));
    std::filesystem::create_directories(path.parent_path());
    constexpr int samples = 433;
    std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(netcdf ? "" : path.c_str(), samples, samples, 1, GDT_Float32, nullptr), GDALClose);
    if (!dataset) throw std::runtime_error("Could not create relief test tile");
    if (etopoMetadata && (dataset->SetMetadataItem("summary", "ETOPO 2022 test fixture") != CE_None ||
                          dataset->SetMetadataItem("description", "Topography; EGM2008 height") != CE_None)) {
        throw std::runtime_error("Could not describe the relief test tile");
    }

    const auto bounds = chart::reliefTileBounds(tile);
    const double pixelSize = (bounds.east - bounds.west) / 384;
    const double west = bounds.west - pixelSize * 24.5;
    const double north = bounds.north + pixelSize * 24.5;
    double geotransform[]{west, pixelSize, 0, north, 0, -pixelSize};
    if (useNetcdf) {
        const auto latitude = [](double y) {
            constexpr auto radians = std::numbers::pi / 180.0;
            return std::atan(std::sinh(y * radians / chart::metersPerDegree)) / radians;
        };
        geotransform[0] = west / chart::metersPerDegree + 360;
        geotransform[1] = pixelSize / chart::metersPerDegree;
        geotransform[3] = latitude(north);
        geotransform[5] = (latitude(north - samples * pixelSize) - geotransform[3]) / samples;
    }
    OGRSpatialReference coordinates;
    if (coordinates.importFromEPSG(useNetcdf ? 4326 : 3857) != OGRERR_NONE ||
        dataset->SetSpatialRef(&coordinates) != CE_None ||
        dataset->SetGeoTransform(geotransform) != CE_None) {
        throw std::runtime_error("Could not georeference relief test tile");
    }

    // Alternating raised and submerged ridges let the smoke test detect relief
    // even when a flat color or the orthographic camera alone would look similar.
    const auto center = chart::mercator(-71, 42.34);
    std::vector<float> elevation(samples * samples);
    for (int row = 0; row < samples; ++row) {
        const double latitude = geotransform[3] + (row + 0.5) * geotransform[5];
        const double dy = (useNetcdf ? chart::mercator(0, latitude).y : latitude) - center.y;
        for (int column = 0; column < samples; ++column) {
            const auto dx = west + (column + 0.5) * pixelSize - center.x;
            elevation[row * samples + column] = static_cast<float>(
                100 * std::cos(dx / 250.0) + 135 * std::sin((dy + dx) / 600.0)) + lift;
        }
    }
    if (dataset->GetRasterBand(1)->RasterIO(GF_Write, 0, 0, samples, samples, elevation.data(),
                                           samples, samples, GDT_Float32, 0, 0) != CE_None) {
        throw std::runtime_error("Could not write relief test elevations");
    }
    if (netcdf) {
        path.replace_extension(".nc");
        std::unique_ptr<GDALDataset, decltype(&GDALClose)> output(
            netcdf->CreateCopy(path.c_str(), dataset.get(), true, nullptr, nullptr, nullptr), GDALClose);
        if (!output) throw std::runtime_error("Could not write relief NetCDF fixture");
    }
}


// A padded Web Mercator GeoTIFF with 40 intervals across the tile.
template<class Sample>
void writeElevationFixture(const std::filesystem::path& path, chart::Bounds tile, Sample sample, float missing = noElevation) {
    constexpr int intervals = 40;
    constexpr int pixels = intervals + 8;
    const double step = (tile.east - tile.west) / intervals;
    const double west = tile.west - 3.5 * step;
    const double north = tile.north + 3.5 * step;
    auto* driver = GetGDALDriverManager()->GetDriverByName("GTiff");
    if (!driver) throw std::runtime_error("GTiff is unavailable for the relief fusion fixture");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        driver->Create(path.c_str(), pixels, pixels, 1, GDT_Float32, nullptr), GDALClose);
    double transform[]{west, step, 0, north, 0, -step};
    OGRSpatialReference coordinates;
    if (!raster || coordinates.importFromEPSG(3857) != CE_None || raster->SetSpatialRef(&coordinates) != CE_None ||
        raster->SetGeoTransform(transform) != CE_None) {
        throw std::runtime_error("Could not georeference the relief fusion fixture");
    }
    std::array<float, pixels * pixels> values{};
    for (int row = 0; row < pixels; ++row) {
        for (int column = 0; column < pixels; ++column) {
            values[row * pixels + column] = sample(west + (column + 0.5) * step, north - (row + 0.5) * step);
        }
    }
    auto* band = raster->GetRasterBand(1);
    if (band->SetNoDataValue(missing) != CE_None || band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, pixels, pixels, values.data(), pixels, pixels, GDT_Float32, 0, 0,
                       nullptr) != CE_None) {
        throw std::runtime_error("Could not populate the relief fusion fixture");
    }
}

} // namespace relief_fixtures
