/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

// Small synthetic rasters, polygons and mesh probes shared by the relief tests.

#include "relief/relief_loader.hpp"
#include "relief/relief_mesh.hpp"

#include <gdal_priv.h>
#include <ogr_geometry.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <numbers>
#include <optional>
#include <initializer_list>
#include <locale>
#include <sstream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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


// A Web Mercator GeoTIFF whose pixel centres fall on the nodes of a 40-interval
// mesh over the tile, with a few nodes of padding.
template<class Sample>
void writeElevationFixture(const std::filesystem::path& path, chart::Bounds tile, Sample sample) {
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
    if (band->SetNoDataValue(noElevation) != CE_None || band->SetUnitType("m") != CE_None ||
        band->RasterIO(GF_Write, 0, 0, pixels, pixels, values.data(), pixels, pixels, GDT_Float32, 0, 0,
                       nullptr) != CE_None) {
        throw std::runtime_error("Could not populate the relief fusion fixture");
    }
}

inline std::optional<std::size_t> vertexAt(const chart::ReliefMesh& mesh, chart::Point point) {
    const auto vertex = std::ranges::find_if(mesh.vertices, [&](const chart::ReliefVertex& item) {
        return std::abs(mesh.origin.x + item.x - point.x) < 0.01 &&
               std::abs(mesh.origin.y + item.y - point.y) < 0.01;
    });
    if (vertex == mesh.vertices.end()) return std::nullopt;
    return static_cast<std::size_t>(vertex - mesh.vertices.begin());
}

// The drawn elevation of the mesh vertex at a global position.
inline float heightAt(const chart::ReliefMesh& mesh, chart::Point point) {
    const auto index = vertexAt(mesh, point);
    if (!index || !std::isfinite(mesh.vertices[*index].elevation)) {
        throw std::runtime_error("The mesh is missing a required geographic height");
    }
    return mesh.vertices[*index].elevation;
}

// The physical elevation of the mesh vertex at a global position.
inline float physicalAt(const chart::ReliefMesh& mesh, chart::Point point) {
    const auto index = vertexAt(mesh, point);
    if (!index || mesh.physical.size() != mesh.vertices.size()) {
        throw std::runtime_error("The mesh is missing a required physical elevation");
    }
    return mesh.physical[*index];
}

// Interpolated drawn elevation of every face that covers a position; nullopt
// where no face does.
inline std::optional<float> surfaceAt(const chart::ReliefMesh& mesh, chart::Point position) {
    const chart::Point point{position.x - mesh.origin.x, position.y - mesh.origin.y};
    const auto cross = [](chart::Point a, chart::Point b) { return a.x * b.y - a.y * b.x; };
    for (std::size_t face = 0; face < mesh.indices.size(); face += 3) {
        const auto& a = mesh.vertices.at(mesh.indices.at(face));
        const auto& b = mesh.vertices.at(mesh.indices.at(face + 1));
        const auto& c = mesh.vertices.at(mesh.indices.at(face + 2));
        const chart::Point ab{static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y};
        const chart::Point ac{static_cast<double>(c.x) - a.x, static_cast<double>(c.y) - a.y};
        const chart::Point ap{point.x - a.x, point.y - a.y};
        const double area = cross(ab, ac);
        if (std::abs(area) < 1e-10) continue;
        const double wb = cross(ap, ac) / area;
        const double wc = cross(ab, ap) / area;
        const double wa = 1 - wb - wc;
        if (std::min({wa, wb, wc}) < -0.00001) continue;
        return static_cast<float>(wa * a.elevation + wb * b.elevation + wc * c.elevation);
    }
    return std::nullopt;
}

inline OGRPolygon polygon(std::span<const chart::Point> points) {
    OGRLinearRing ring;
    for (const auto point : points) ring.addPoint(point.x, point.y);
    ring.closeRings();
    OGRPolygon area;
    if (area.addRing(&ring) != OGRERR_NONE) throw std::runtime_error("Cannot create the coastal fixture polygon");
    return area;
}

inline std::vector<unsigned char> encodePolygon(const OGRGeometry& area) {
    std::vector<unsigned char> bytes(area.WkbSize());
    if (area.exportToWkb(wkbNDR, bytes.data()) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode the coastal fixture polygon");
    }
    return bytes;
}

// Every face covering the position must have the material (if given) and an
// interpolated drawn elevation within [lower, upper].
inline void expectSurface(const chart::ReliefMesh& mesh, chart::Point position,
                          std::optional<chart::ReliefMaterial> material, float lower, float upper) {
    const chart::Point point{position.x - mesh.origin.x, position.y - mesh.origin.y};
    const auto cross = [](chart::Point a, chart::Point b) { return a.x * b.y - a.y * b.x; };
    bool found = false;
    for (std::size_t face = 0; face < mesh.indices.size(); face += 3) {
        const auto& a = mesh.vertices.at(mesh.indices.at(face));
        const auto& b = mesh.vertices.at(mesh.indices.at(face + 1));
        const auto& c = mesh.vertices.at(mesh.indices.at(face + 2));
        const chart::Point ab{static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y};
        const chart::Point ac{static_cast<double>(c.x) - a.x, static_cast<double>(c.y) - a.y};
        const chart::Point ap{point.x - a.x, point.y - a.y};
        const double area = cross(ab, ac);
        if (std::abs(area) < 1e-10) continue;
        const double wb = cross(ap, ac) / area;
        const double wc = cross(ab, ap) / area;
        const double wa = 1 - wb - wc;
        if (std::min({wa, wb, wc}) < -0.00001) continue;
        const double height = wa * a.elevation + wb * b.elevation + wc * c.elevation;
        if ((material && (a.material != *material || b.material != *material || c.material != *material)) ||
            !(height >= lower && height <= upper)) {
            throw std::runtime_error("Wrong coastal surface at (" + std::to_string(position.x) + ", " +
                std::to_string(position.y) + "), elevation " + std::to_string(height));
        }
        found = true;
    }
    if (!found) {
        throw std::runtime_error("Missing coastal surface at (" + std::to_string(position.x) + ", " +
                                 std::to_string(position.y) + ")");
    }
}

struct GridSurface {
    std::string key;
    std::string datum; // VerticalDatum::id
    bool tidal{};
};

// BBN-VERTICAL-SEPARATION-GRID text with a NAVD88 pivot. zero(surface,
// longitude, latitude) gives the NAVD88 height of each surface's zero;
// NaN marks a node outside the surface's model.
template<class Zero>
std::string separationGrid(const std::string& name, chart::Bounds box, int columns, int rows,
                           std::span<const GridSurface> surfaces, Zero zero, double uncertainty = 0.05) {
    std::ostringstream text;
    text.imbue(std::locale::classic());
    text.precision(17);
    text << "BBN-VERTICAL-SEPARATION-GRID 1\nname " << name << "\ntitle Synthetic " << name
         << "\nmodel synthetic test model\nmodel-version 1\npivot NAVD88\nwest " << box.west << "\nsouth "
         << box.south << "\neast " << box.east << "\nnorth " << box.north << "\ncolumns " << columns
         << "\nrows " << rows << '\n';
    for (const auto& surface : surfaces) {
        text << "surface " << surface.key << ' ' << surface.datum << (surface.tidal ? " tidal\n" : " geodetic\n");
    }
    text << "data\n";
    for (int row = 0; row < rows; ++row) {
        const double latitude = box.north - row * (box.north - box.south) / (rows - 1);
        for (int column = 0; column < columns; ++column) {
            const double longitude = box.west + column * (box.east - box.west) / (columns - 1);
            for (std::size_t s = 0; s < surfaces.size(); ++s) {
                const double value = zero(s, longitude, latitude);
                text << (s == 0 ? "" : " ");
                if (std::isfinite(value)) text << value << ' ' << uncertainty;
                else text << "nan nan";
            }
            text << '\n';
        }
    }
    return text.str();
}

inline chart::VerticalDatumModel datumModel(std::initializer_list<std::string> grids) {
    const std::vector<std::string_view> views(grids.begin(), grids.end());
    return chart::VerticalDatumModel::parse(views);
}

// A model in which a source datum's zero lies `separation` metres above a
// frame datum's zero across a whole geographic box, so that
// z_frame = z_source + separation.
inline chart::VerticalDatumModel constantModel(const chart::VerticalDatum& source, const chart::VerticalDatum& frame,
                                               double separation, chart::Bounds box = {-1, -1, 1, 1},
                                               const std::string& name = "constant") {
    // NAVD88 is the pivot: its zero is 0 and it has no surface of its own.
    // Otherwise put the pivot between the zeros, so neither datum is the pivot.
    const double base = source == chart::VerticalDatum::navd88() ? -separation :
                        frame == chart::VerticalDatum::navd88() ? 0.0 : 0.25;
    std::vector<GridSurface> surfaces;
    std::vector<double> zeros;
    if (source != chart::VerticalDatum::navd88()) {
        surfaces.push_back({"source", source.id, false});
        zeros.push_back(base + separation);
    }
    if (frame != chart::VerticalDatum::navd88()) {
        surfaces.push_back({"frame", frame.id, true});
        zeros.push_back(base);
    }
    return datumModel({separationGrid(name, box, 3, 3, surfaces, [&](std::size_t surface, double, double) {
        return zeros[surface];
    })});
}

} // namespace relief_fixtures
