/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/openseamap_ingestion.hpp"

#include "charts/openseamap_land_surface.hpp"
#include "downloader/openseamap_catalog.hpp"
#include "enc/openseamap.hpp"
#include "scheduler/resource_manager.hpp"

#include <ogr_api.h>
#include <ogr_geometry.h>

#include <array>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <syncstream>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Geometry = std::unique_ptr<OGRGeometry>;
constexpr std::string_view marineWaterName = "osm-marine-water.zip";
constexpr std::array companions{".coverage.wkb", ".source-url", ".source-version", ".water.geojson", ".land.geojson"};

fs::path sidecar(const fs::path& raw, std::string_view suffix) {
    auto path = raw;
    return path.concat(suffix);
}

Geometry readGeometry(std::span<const std::uint8_t> bytes) {
    OGRGeometry* result{};
    if (OGRGeometryFactory::createFromWkb(bytes.data(), nullptr, &result, bytes.size(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Invalid OpenSeaMap geometry");
    }
    return Geometry(result);
}

Geometry sourceFootprint(const fs::path& source) {
    const auto& service = openseamapCoverageGeometry();
    const auto path = sidecar(source, ".coverage.wkb");
    if (!fs::is_regular_file(path)) return Geometry(service.clone());
    const auto bytes = fs::file_size(path);
    if (!bytes || bytes > openSeaMapFootprintBytes) throw std::runtime_error("Invalid OpenSeaMap source footprint size");
    std::vector<std::uint8_t> wkb(bytes);
    std::ifstream input(path, std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(wkb.data()), static_cast<std::streamsize>(wkb.size()))) {
        throw std::runtime_error("Cannot read OpenSeaMap source footprint");
    }
    const auto package = readGeometry(wkb);
    Geometry clipped(service.Intersection(package.get()));
    if (!clipped || clipped->IsEmpty() || clipped->getDimension() != 2) {
        throw std::runtime_error("OpenSeaMap source has no supported footprint");
    }
    return clipped;
}

void filterRecord(const OGRGeometry& footprint, OGRPreparedGeometryH prepared, const ChartFeature& feature,
                  const ChartRecordConsumer& append) {
    if (!feature.bounds || feature.geometry.empty()) return;
    const auto geometry = readGeometry(feature.geometry);
    if (prepared ? OGRPreparedGeometryContains(prepared, OGRGeometry::ToHandle(geometry.get()))
                 : footprint.Contains(geometry.get())) {
        append(feature);
        return;
    }
    if (!(prepared ? OGRPreparedGeometryIntersects(prepared, OGRGeometry::ToHandle(geometry.get()))
                   : footprint.Intersects(geometry.get()))) return;
    Geometry clipped(geometry->Intersection(&footprint));
    if (!clipped) throw std::runtime_error("Cannot clip OpenSeaMap geometry to its supported footprint");
    if (clipped->IsEmpty() || clipped->getDimension() != geometry->getDimension()) return;
    auto record = feature;
    record.geometry.resize(clipped->WkbSize());
    if (clipped->exportToWkb(wkbNDR, record.geometry.data(), wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot encode clipped OpenSeaMap geometry");
    }
    OGREnvelope bounds;
    clipped->getEnvelope(&bounds);
    record.bounds = FeatureBounds{bounds.MinX, bounds.MinY, bounds.MaxX, bounds.MaxY};
    append(record);
}

std::string sourceMetadata(const fs::path& path) {
    if (!fs::is_regular_file(path) || fs::file_size(path) > 16384) return {};
    std::ifstream input(path);
    return {std::istreambuf_iterator<char>(input), {}};
}

void checkSurfaceWorkspace(const fs::path& workspace, std::uintmax_t limit, std::uintmax_t incoming) {
    if (incoming > limit || (incoming && fs::space(workspace).available < incoming)) {
        throw ResourcePressure("OpenSeaMap surfaces exceed the available temporary storage");
    }
    auto remaining = limit - incoming;
    for (const auto& file : fs::directory_iterator(workspace)) {
        if (!file.is_regular_file()) continue;
        const auto size = file.file_size();
        if (size > remaining) throw ResourcePressure("OpenSeaMap surfaces exceed the temporary disk budget");
        remaining -= size;
    }
}

fs::path automaticMarineSurface(const fs::path& raw, const OGRGeometry* scope = nullptr,
                               const fs::path& packages = {}) {
    if (!raw.filename().string().starts_with("geofabrik-") ||
        !fs::is_regular_file(sidecar(raw, ".coverage.wkb")) ||
        fs::is_regular_file(sidecar(raw, ".water.geojson")) ||
        !sourceMetadata(sidecar(raw, ".source-url")).starts_with("https://download.geofabrik.de/")) {
        return {};
    }
    const auto alias = (packages.empty() ? raw.parent_path() : packages) / marineWaterName;
    std::error_code error;
    const auto ocean = fs::canonical(alias, error);
    if (error || !fs::is_regular_file(ocean) || sourceMetadata(sidecar(ocean, ".source-url")) != openSeaMapMarineWaterUrl) {
        return {};
    }
    return openseamapFootprintMayContainMarineWater(scope ? *scope : *sourceFootprint(raw)) ? ocean : fs::path{};
}

} // namespace

std::vector<fs::path> openSeaMapInputs(const fs::path& raw) {
    const auto source = fs::canonical(raw);
    std::vector<fs::path> files{source};
    for (const auto suffix : companions) {
        auto path = sidecar(source, suffix);
        if (fs::is_regular_file(path)) files.push_back(std::move(path));
    }
    if (auto ocean = automaticMarineSurface(source, nullptr, raw.parent_path()); !ocean.empty()) {
        files.push_back(sidecar(ocean, ".source-url"));
        if (auto version = sidecar(ocean, ".source-version"); fs::is_regular_file(version)) {
            files.push_back(std::move(version));
        }
        files.push_back(std::move(ocean));
    }
    return files;
}

ChartRecordSource readOpenSeaMapRecords(const fs::path& raw, std::string_view cell, const fs::path& workspace,
                                       std::size_t workingBytes, std::uintmax_t temporaryDiskBytes,
                                       std::stop_token stop) {
    const auto scope = sourceFootprint(raw);
    using Prepared = std::unique_ptr<std::remove_pointer_t<OGRPreparedGeometryH>, decltype(&OGRDestroyPreparedGeometry)>;
    const Prepared prepared(OGRCreatePreparedGeometry(OGRGeometry::ToHandle(scope.get())), OGRDestroyPreparedGeometry);
    DatasetMetadata metadata;
    metadata.standard = EncStandard::openSeaMap;
    metadata.cell = cell;
    metadata.producer = openSeaMapProducer;
    metadata.horizontalCrs = "EPSG:4326";
    metadata.compilationScale = 75000;
    auto provenance = sourceMetadata(sidecar(raw, ".source-url"));
    metadata.sourceAttributes = {
        {"provider", std::string("openseamap")}, {"source", provenance.empty() ? raw.filename().string() : std::move(provenance)},
        {"license", std::string("ODbL 1.0 | https://www.openstreetmap.org/copyright")},
        {"filterPolicy", std::string(openSeaMapFilterVersion)},
        {"sourceQuality", std::string("Community mapping. Coverage and aid attributes may be incomplete.")},
        {"authoritativeDepthCoverage", false}};
    if (auto modified = sourceMetadata(sidecar(raw, ".source-version")); !modified.empty()) {
        metadata.sourceAttributes.push_back({"sourceLastModified", std::move(modified)});
    }
    if (auto timestamp = openSeaMapSnapshotTimestamp(raw)) {
        metadata.sourceAttributes.push_back({"sourceTimestamp", std::move(*timestamp)});
    }
    const auto ocean = automaticMarineSurface(raw, scope.get());
    if (!ocean.empty()) {
        metadata.sourceAttributes.push_back({"marineWaterSource",
            std::string(openSeaMapMarineWaterUrl)});
        metadata.sourceAttributes.push_back({"landGeometrySource",
            std::string("Geofabrik package footprint minus FOSSGIS marine water polygons")});
        if (auto version = sourceMetadata(sidecar(ocean, ".source-version")); !version.empty()) {
            metadata.sourceAttributes.push_back({"marineWaterLastModified", std::move(version)});
        }
    }
    std::osyncstream(std::clog) << "Decoding OpenSeaMap " << cell << '\n';
    bool hasGeometry = false;
    auto dataset = spoolNormalizedChartDataset(std::move(metadata), workspace, [&](const ChartRecordConsumer& append) {
        const auto appendGeometry = [&](const ChartFeature& feature) {
            hasGeometry = true;
            append(feature);
        };
        const auto accept = [&](const ChartFeature& feature) {
            filterRecord(*scope, prepared.get(), feature, appendGeometry);
        };
        const auto appendSurface = [&](const ChartFeature& feature) {
            // Allow for the encoded source metadata and buffered bytes the spool has yet to write.
            constexpr std::uintmax_t spoolOverhead = 96 * 1024;
            checkSurfaceWorkspace(workspace, temporaryDiskBytes, feature.geometry.size() + spoolOverhead);
            appendGeometry(feature);
        };
        const auto water = sidecar(raw, ".water.geojson");
        const auto land = sidecar(raw, ".land.geojson");
        const ChartRecordReplay supplementalWater = [&](const ChartRecordConsumer& stageWater) {
            const auto surface = [&](const ChartFeature& feature) {
                if (feature.sourceType == "osm:marine-water") stageWater(feature);
                appendSurface(feature);
            };
            if (fs::is_regular_file(water)) decodeOpenSeaMapSurface(water, *scope, true, workingBytes, stop, surface);
            else if (!ocean.empty()) {
                decodeOpenSeaMapMarineSurface(ocean, *scope, cell, workspace, workingBytes, temporaryDiskBytes, stop, surface);
            }
        };
        decodeOpenSeaMap(raw, workspace, workingBytes, stop, accept, temporaryDiskBytes, supplementalWater);
        if (fs::is_regular_file(land)) decodeOpenSeaMapSurface(land, *scope, false, workingBytes, stop, appendSurface);
    }, stop);
    if (!hasGeometry) throw std::runtime_error("No OpenSeaMap geometry in the supported footprint for " + std::string(cell));
    checkSurfaceWorkspace(workspace, temporaryDiskBytes, 0);
    return dataset;
}

} // namespace chart
