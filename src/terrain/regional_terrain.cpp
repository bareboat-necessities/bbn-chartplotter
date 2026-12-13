/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/regional_terrain.hpp"

#include "relief/raster_sidecars.hpp"
#include "relief/relief_loader.hpp"
#include "relief/relief_profile.hpp"
#include "terrain/elevation_raster.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <exception>
#include <numbers>
#include <ranges>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

constexpr int maxNetCdfDimension = 2048;
constexpr int transitionIntervals = 4;
constexpr std::string_view normalizationVersion = "regional-heightfield-v5";
constexpr std::string_view landRefinementVersion = "copernicus-land-refinement-v1";
constexpr std::string_view gebcoDoi = "10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa";
constexpr std::array copernicusSources{ReliefProvider::copernicus30, ReliefProvider::copernicus90};

std::optional<std::array<double, 2>> axisRange(const char* metadata) {
    if (!metadata) return std::nullopt;
    std::string_view range{metadata};
    if (!range.starts_with('{') || !range.ends_with('}')) return std::nullopt;
    range.remove_prefix(1);
    range.remove_suffix(1);
    const auto comma = range.find(',');
    if (comma == std::string_view::npos) return std::nullopt;
    std::array<double, 2> result{};
    const std::array endpoints{range.substr(0, comma), range.substr(comma + 1)};
    for (std::size_t i = 0; i < endpoints.size(); ++i) {
        auto endpoint = endpoints[i];
        const auto start = endpoint.find_first_not_of(' ');
        if (start == std::string_view::npos) return std::nullopt;
        endpoint.remove_prefix(start);
        const auto end = endpoint.data() + endpoint.size();
        const auto parsed = std::from_chars(endpoint.data(), end, result[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(result[i])) return std::nullopt;
    }
    return result[0] < result[1] ? std::optional{result} : std::nullopt;
}

void restoreEtopoCellCenters(GDALDataset& input, std::array<double, 6>& transform) {
    const int width = input.GetRasterXSize();
    const int height = input.GetRasterYSize();
    const auto longitude = axisRange(input.GetMetadataItem("longitude#actual_range"));
    const auto latitude = axisRange(input.GetMetadataItem("latitude#actual_range"));
    if (longitude && latitude && width > 1 && height > 1) {
        // Subset coordinate ranges describe the first and last sample centers.
        // GDAL uses them as cell edges for this ERDDAP dataset's node_offset.
        const auto stepX = ((*longitude)[1] - (*longitude)[0]) / (width - 1);
        const auto stepY = ((*latitude)[1] - (*latitude)[0]) / (height - 1);
        transform = {(*longitude)[0] - stepX * 0.5, stepX, 0.0, (*latitude)[1] + stepY * 0.5, 0.0, -stepY};
    }
}

void alignLongitude(std::array<double, 6>& transform, int width, double targetLongitude) {
    // Use the world copy nearest the target tile for geographic rasters.
    const auto center = transform[0] + transform[1] * width * 0.5;
    transform[0] -= std::round((center - targetLongitude) / 360.0) * 360.0;
}

bool nativeGebcoGrid(GDALDataset& dataset, const std::array<double, 6>& transform) {
    const auto* projection = dataset.GetSpatialRef();
    if (!projection || !projection->IsGeographic() || projection->IsCompound() ||
        std::abs(projection->GetSemiMajor() - 6378137.0) > 0.01 ||
        std::abs(projection->GetInvFlattening() - 298.257223563) > 1e-6 ||
        std::abs(projection->GetPrimeMeridian()) > 1e-10 ||
        std::abs(projection->GetAngularUnits() - std::numbers::pi / 180.0) > 1e-10) return false;

    const auto* doi = dataset.GetMetadataItem("NC_GLOBAL#identifier_product_doi");
    auto* band = dataset.GetRasterBand(1);
    const auto* variable = band->GetMetadataItem("NETCDF_VARNAME");
    const auto* units = band->GetUnitType();
    int hasNoData = false;
    const auto noData = band->GetNoDataValue(&hasNoData);
    if (!doi || !std::string_view(doi).ends_with(gebcoDoi) || !variable || std::string_view(variable) != "elevation" ||
        band->GetRasterDataType() != GDT_Int16 || !units || std::string_view(units) != "m" ||
        band->GetScale() != 1.0 || band->GetOffset() != 0.0 || !hasNoData || noData != -32767.0) return false;

    const auto [west, xStep, xRotation, north, yRotation, yStep] = transform;
    const double east = west + xStep * dataset.GetRasterXSize();
    const double south = north + yStep * dataset.GetRasterYSize();
    constexpr double epsilon = 1e-7;
    return dataset.GetRasterXSize() > 1 && dataset.GetRasterYSize() > 1 &&
        std::ranges::all_of(transform, [](double value) { return std::isfinite(value); }) &&
        xStep > 0.0 && yStep < 0.0 && xRotation == 0.0 && yRotation == 0.0 &&
        west >= -180.0 - epsilon && east <= 180.0 + epsilon && south >= -90.0 - epsilon && north <= 90.0 + epsilon;
}

// Not cached in thread_local storage: GDAL's per-thread PROJ context is
// destroyed before such objects at thread exit.
OGRSpatialReference spatialReference(int epsg) {
    OGRSpatialReference reference;
    if (reference.importFromEPSG(epsg) != OGRERR_NONE) {
        throw std::runtime_error("Cannot initialize EPSG:" + std::to_string(epsg));
    }
    return reference;
}

std::string fileIdentity(const fs::path& path) {
    struct stat status{};
    if (::stat(path.c_str(), &status) != 0) {
        throw std::runtime_error("Cannot read NetCDF relief grid " + path.string());
    }
    // Copying or touching a file cannot set its change time, so a replaced
    // download always has a new identity.
    return std::to_string(status.st_size) + "-" + std::to_string(status.st_mtim.tv_sec) + "." +
           std::to_string(status.st_mtim.tv_nsec) + "-" + std::to_string(status.st_ctim.tv_sec) + "." +
           std::to_string(status.st_ctim.tv_nsec) + relief_detail::rasterSidecarIdentity(path, true);
}

// A converted grid. When the download's directory cannot be written, the
// conversion is a temporary file held by the regional sampler.
class ConvertedGrid {
public:
    ConvertedGrid() = default;
    ConvertedGrid(fs::path path, bool temporary) : path_(std::move(path)), temporary_(temporary) {}
    ConvertedGrid(ConvertedGrid&& other) noexcept
        : path_(std::move(other.path_)), temporary_(std::exchange(other.temporary_, false)) {}
    ConvertedGrid& operator=(ConvertedGrid&&) = delete;
    ~ConvertedGrid() {
        if (!temporary_) return;
        std::error_code ignored;
        fs::remove(path_, ignored);
    }
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
    bool temporary_{};
};

// The elevation sampler reads GeoTIFF or HGT. ERDDAP serves signed NOAA
// elevation samples in NetCDF, so copy the numeric band and georeference it.
// The copy is kept beside the download, named by the download's size,
// modification and change times and any sidecar identity. Reuse the copy
// until the download or its companions change.
ConvertedGrid netCdfAsGeoTiff(const ReliefRaster& raster, double targetLongitude,
                              bool verifyNativeGebco, std::stop_token stop) {
    registerGdalDrivers();
    const auto& source = raster.path;
    const bool gebco = raster.source == "GEBCO 2026";
    const auto identity = fileIdentity(source);
    constexpr std::array<const char*, 2> drivers{"netCDF", nullptr};
    Dataset input(static_cast<GDALDataset*>(GDALOpenEx(source.c_str(), GDAL_OF_RASTER,
                  drivers.data(), nullptr, nullptr)), &GDALClose);
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    std::array<double, 6> transform{};
    if (!input || !tiff || input->GetRasterCount() != 1 ||
        input->GetRasterXSize() > maxNetCdfDimension || input->GetRasterYSize() > maxNetCdfDimension ||
        input->GetGeoTransform(transform.data()) != CE_None) {
        if (verifyNativeGebco) return {};
        throw std::runtime_error("Invalid NetCDF relief grid " + source.string());
    }
    if (verifyNativeGebco && !nativeGebcoGrid(*input, transform)) return {};
    const bool geographic = !input->GetSpatialRef() || input->GetSpatialRef()->IsGeographic();
    if (geographic) {
        // CEDA supplies GEBCO cell edges directly. Only the ERDDAP style
        // NetCDF inputs need the coordinate-center correction above.
        if (!gebco) restoreEtopoCellCenters(*input, transform);
        alignLongitude(transform, input->GetRasterXSize(), targetLongitude);
    }

    // The world copy chosen for the target also selects the converted file.
    const auto suffix = (gebco ? ".gebco.x" : ".x") + std::to_string(std::llround(transform[0] * 1e6)) + ".tif";
    auto output = source;
    output += "." + identity + suffix;
    std::error_code error;
    if (fs::is_regular_file(output, error)) return {output, false};
    // A read-only cache converts into the system temporary directory for sampling.
    const auto directory = source.has_parent_path() ? source.parent_path() : fs::path{"."};
    const bool shared = ::access(directory.c_str(), W_OK) == 0;
    const auto unique = ".partial-" + std::to_string(::getpid()) + "-" +
                        std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    auto partial = output;
    partial += unique;
    // Experiment 1 recognizes GeoTIFF rasters by their extension.
    if (!shared) partial = fs::temp_directory_path() / (source.filename().string() + "." + identity + unique + suffix);
    const auto discard = [&] { fs::remove(partial, error); };
    const auto progress = [](double, const char*, void* token) {
        return static_cast<int>(!static_cast<const std::stop_token*>(token)->stop_requested());
    };
    {
        Dataset raster(tiff->CreateCopy(partial.c_str(), input.get(), false, nullptr, progress, &stop), &GDALClose);
        if (stop.stop_requested()) {
            raster.reset();
            discard();
            return {};
        }
        if (!raster) {
            discard();
            throw std::runtime_error("Cannot decode NetCDF relief grid " + source.string());
        }
        if (raster->SetGeoTransform(transform.data()) != CE_None) {
            raster.reset();
            discard();
            throw std::runtime_error("Cannot position NetCDF relief grid " + source.string());
        }
        // ERDDAP's ETOPO grid longitude and latitude are WGS 84 even when
        // the response omits a `grid_mapping` variable.
        if (!raster->GetSpatialRef()) {
            const auto geographic = spatialReference(4326);
            if (raster->SetSpatialRef(&geographic) != CE_None) {
                raster.reset();
                discard();
                throw std::runtime_error("Cannot georeference NetCDF relief grid " + source.string());
            }
        }
        // GDAL reports write failures while it closes the dataset.
        CPLErrorReset();
        raster.reset();
        if (CPLGetLastErrorType() >= CE_Failure) {
            discard();
            throw std::runtime_error("Cannot write the converted relief grid " + output.string());
        }
    }
    if (fileIdentity(source) != identity) {
        discard();
        throw std::runtime_error("NetCDF relief grid changed while converting " + source.string());
    }
    if (!shared) return {partial, true};
    fs::rename(partial, output, error);
    if (error) {
        discard();
        throw std::runtime_error("Cannot store the converted relief grid " + output.string());
    }
    // Remove conversions of earlier downloads of this grid.
    const auto prefix = source.filename().string() + ".";
    for (const auto& entry : fs::directory_iterator(source.parent_path(), error)) {
        const auto name = entry.path().filename().string();
        if (name.starts_with(prefix) && name.ends_with(suffix) && entry.path() != output &&
            name.find(".partial-") == std::string::npos) {
            std::error_code ignored;
            fs::remove(entry.path(), ignored);
        }
    }
    return {output, false};
}


TerrainTileId anchorId(const RegionalReliefInputs& anchor) {
    return {anchor.tile.zoom, anchor.tile.x, anchor.tile.y};
}

std::string rawIdentity(const ReliefRaster& source) {
    if (source.path.extension() != ".nc") return relief_detail::rawTiffIdentity(source.path);
    struct stat status{};
    if (::lstat(source.path.c_str(), &status) != 0 || !S_ISREG(status.st_mode)) return {};
    return relief_detail::fileIdentity(status) + relief_detail::rasterSidecarIdentity(source.path, true);
}

bool matchesAnchor(const HeightTile& world, const RegionalReliefInputs& anchor) {
    return world.id.zoom > 0 && validTerrainTileId(world.id) && world.id == anchorId(anchor);
}

void addText(Xxh64& hash, std::string_view text) {
    const auto count = static_cast<std::uint64_t>(text.size());
    hash.add(&count, sizeof(count));
    if (!text.empty()) hash.add(text.data(), text.size());
}

std::vector<float> sampleReliefCrop(const ReliefRaster& source, Bounds bounds,
                                    const OGRSpatialReference& target, int intervals, int halo,
                                    bool verifyNativeGebco, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    std::optional<ConvertedGrid> converted;
    if (source.path.extension() == ".nc") {
        const relief_profile::Scope timer(relief_profile::Stage::regionalNetcdf);
        converted.emplace(netCdfAsGeoTiff(source, bounds.center().x / metersPerDegree, verifyNativeGebco, stop));
    }
    if (stop.stop_requested()) return {};
    const auto& path = converted ? converted->path() : source.path;
    if (path.empty()) return {};
    const auto step = (bounds.east - bounds.west) / intervals;
    const auto width = intervals + 1 + halo * 2;
    const std::array input{path};
    const auto resampling = verifyNativeGebco ? harbor::ElevationResampling::pointwise :
                                               harbor::ElevationResampling::adaptive;
    return harbor::sampleElevationRasters(input, target, bounds.west - halo * step,
        -(bounds.north + halo * step), step, width, width, stop, resampling);
}

bool validElevation(float elevation) {
    return std::isfinite(elevation) && std::abs(elevation) <= 12'000;
}

bool eligibleDonor(const RegionalReliefRaster& source) noexcept {
    return regionalTerrainProvider(source.raster) == source.provider;
}

bool eligibleLandModifier(const RegionalReliefRaster& source) noexcept {
    const auto& raster = source.raster;
    const std::string_view path = raster.path.native();
    return std::ranges::find(copernicusSources, source.provider) != copernicusSources.end() &&
           raster.kind == ReliefRasterKind::landDem && raster.landOnly && raster.footprint.empty() &&
           !raster.identity.empty() && raster.datum.id == "EGM2008" &&
           raster.source == reliefProviderInfo(source.provider).name &&
           (path.ends_with(".tif") || path.ends_with(".tiff"));
}

int distanceToEdge(int x, int y) {
    constexpr auto last = HeightTile::intervals;
    return std::min({x, y, last - x, last - y});
}

float transitionWeight(int distance) {
    const auto t = static_cast<float>(std::clamp(distance, 0, transitionIntervals)) / transitionIntervals;
    return t * t * (3.0F - 2.0F * t);
}

} // namespace

std::optional<ReliefProvider> regionalTerrainProvider(const ReliefRaster& raster) noexcept {
    if (raster.kind != ReliefRasterKind::regional || raster.landOnly || !raster.footprint.empty() ||
        raster.identity.empty()) return {};
    const std::string_view path = raster.path.native();
    const bool denseTiff = (path.ends_with(".tif") || path.ends_with(".tiff")) &&
        raster.coverage != ReliefRasterCoverage::unchecked;
    if (raster.source == "ETOPO 2022" && raster.datum.id == "EGM2008" && (path.ends_with(".nc") || denseTiff)) {
        return ReliefProvider::etopo;
    }
    if (raster.source == "GEBCO 2026" && raster.datum.id == "regional:GEBCO:2026_NOMINAL_MSL" &&
        raster.nativePreview == ReliefNativePreview::combined && path.ends_with(".nc")) {
        return ReliefProvider::gebco;
    }
    if (!denseTiff || raster.nativePreview != ReliefNativePreview::combined) return {};
    if (raster.source == reliefProviderInfo(ReliefProvider::ausBathyTopo).name &&
        raster.datum.id == "regional:AUSBATHYTOPO:2023_NOMINAL_MSL") {
        return ReliefProvider::ausBathyTopo;
    }
    if (raster.source == reliefProviderInfo(ReliefProvider::noaaCrm).name &&
        (raster.datum.id == "EGM2008" || raster.datum.id == "regional:NOAA:CRM:HAWAII_MSL" ||
         raster.datum.id == "regional:NOAA:CRM:PUERTO_RICO_MSL")) {
        return ReliefProvider::noaaCrm;
    }
    return {};
}

const ReliefRaster* regionalTerrainRaster(const RegionalReliefInputs& anchor) noexcept {
    if (anchor.charted) return nullptr;
    const auto candidate = std::ranges::find_if(anchor.rasters, eligibleDonor);
    return candidate != anchor.rasters.end() ? &candidate->raster : nullptr;
}

bool sameRegionalTerrainRasters(const RegionalReliefInputs& a, const RegionalReliefInputs& b) {
    const auto sameRaster = [](const RegionalReliefRaster& left, const RegionalReliefRaster& right) {
        // Survey annotations such as GEBCO type identifiers do not change its elevations.
        return left.provider == right.provider && left.raster.path.native() == right.raster.path.native() &&
               left.raster.identity == right.raster.identity && left.raster.datum == right.raster.datum &&
               left.raster.source == right.raster.source;
    };
    auto aDonors = a.rasters | std::views::filter(eligibleDonor);
    auto bDonors = b.rasters | std::views::filter(eligibleDonor);
    if (!std::ranges::equal(aDonors, bDonors, sameRaster)) return false;
    if (!std::ranges::any_of(aDonors, [](const auto& source) { return source.provider == ReliefProvider::gebco; })) {
        return true;
    }
    return std::ranges::equal(a.rasters | std::views::filter(eligibleLandModifier),
                              b.rasters | std::views::filter(eligibleLandModifier), sameRaster);
}

std::optional<std::string> regionalTerrainGeneration(const HeightTile& world, const RegionalReliefInputs& anchor) {
    if (anchor.charted || !matchesAnchor(world, anchor)) return {};

    Xxh64 hash;
    addText(hash, normalizationVersion);
    const auto addRaster = [&](const RegionalReliefRaster& source) {
        const auto& raster = source.raster;
        const auto& provider = reliefProviderInfo(source.provider);
        addText(hash, provider.key);
        addText(hash, provider.version);
        addText(hash, raster.path.native());
        addText(hash, raster.identity);
        addText(hash, raster.datum.id);
    };
    std::uint64_t donors{};
    bool hasGebco{};
    for (const auto& source : anchor.rasters | std::views::filter(eligibleDonor)) {
        if (rawIdentity(source.raster) != source.raster.identity) continue;
        ++donors;
        hasGebco |= source.provider == ReliefProvider::gebco;
        addRaster(source);
    }
    if (donors == 0) return {};
    hash.add(&donors, sizeof(donors));
    std::uint64_t modifiers{};
    if (hasGebco) {
        for (const auto& source : anchor.rasters | std::views::filter(eligibleLandModifier)) {
            if (rawIdentity(source.raster) != source.raster.identity) continue;
            if (modifiers++ == 0) addText(hash, landRefinementVersion);
            addRaster(source);
        }
    }
    if (modifiers != 0) hash.add(&modifiers, sizeof(modifiers));
    addText(hash, world.provenance.source);
    addText(hash, world.provenance.version);
    addText(hash, world.provenance.datum);
    const std::array coordinates{world.id.zoom, world.id.x, world.id.y};
    hash.add(coordinates.data(), sizeof(coordinates));
    hash.add(world.elevations.data(), sizeof(world.elevations));
    hash.add(world.classification.data(), sizeof(world.classification));
    const std::array accuracy{world.maximumError, world.provenance.resolutionMetres, world.provenance.uncertaintyMetres};
    hash.add(accuracy.data(), sizeof(accuracy));
    return std::string(normalizationVersion) + ':' + std::to_string(hash.value());
}

namespace {

std::shared_ptr<HeightTile> composeRegionalRaster(const HeightTile& world, const ReliefRaster& raster,
                                                  ReliefProvider source, std::stop_token stop) {
    const auto bounds = terrainTileBounds(world.id);
    const auto projection = spatialReference(3857);
    const auto& provider = reliefProviderInfo(source);
    constexpr auto last = HeightTile::intervals;
    const auto heights = sampleReliefCrop(raster, bounds, projection, last, HeightTile::halo,
                                         provider.id == ReliefProvider::gebco, stop);
    if (stop.stop_requested() || heights.size() != world.elevations.size() || rawIdentity(raster) != raster.identity) {
        return {};
    }

    auto result = std::make_shared<HeightTile>(world);
    bool changed = false;
    // Keep the shared edge and the samples on either side canonical. The
    // vertex shader differentiates those samples when lighting the edge.
    for (int y = 1; y < last; ++y) {
        for (int x = 1; x < last; ++x) {
            const auto nearestEdge = distanceToEdge(x, y);
            if (nearestEdge == 1) continue;
            const auto i = HeightTile::sampleIndex(x, y);
            if (!validElevation(heights[i]) || world.elevations[i] == HeightTile::noData) {
                return {};
            }
            const auto weight = transitionWeight(nearestEdge);
            const auto elevation = static_cast<std::int16_t>(std::lround(
                std::lerp(static_cast<float>(world.elevations[i]), heights[i], weight)));
            changed |= elevation != world.elevations[i];
            result->elevations[i] = elevation;
            result->classification[i] = elevation > 0 ? TerrainSurface::land : TerrainSurface::water;
        }
    }
    if (!changed) return {};

    if (provider.id == ReliefProvider::gebco) {
        result->regionalElevations.resize(heights.size(), HeightTile::noData);
        std::ranges::transform(heights, result->regionalElevations.begin(), [](float height) {
            return validElevation(height) ? static_cast<std::int16_t>(std::lround(height)) : HeightTile::noData;
        });
    }

    result->provenance = {
        .source = world.provenance.source + " / " + std::string(provider.name),
        .version = std::string(provider.version),
        .datum = "Visual blend of " + world.provenance.datum + " and " + raster.datum.id,
        .datumStatus = TerrainDatumStatus::approximate,
    };
    return result;
}

bool applyLandModifier(HeightTile& tile, const ReliefRaster& raster, std::stop_token stop) {
    if (rawIdentity(raster) != raster.identity) return false;
    constexpr auto last = HeightTile::intervals;
    constexpr auto halo = HeightTile::halo;
    const auto heights = sampleReliefCrop(raster, terrainTileBounds(tile.id), spatialReference(3857),
                                          last, halo, false, stop);
    if (stop.stop_requested() || heights.size() != tile.elevations.size() || rawIdentity(raster) != raster.identity) {
        return false;
    }

    std::array<bool, HeightTile::side * HeightTile::side> land{};
    for (std::size_t i = 0; i < land.size(); ++i) {
        land[i] = tile.classification[i] == TerrainSurface::land && tile.elevations[i] > 0 &&
                  tile.regionalElevations[i] > 0 && validElevation(heights[i]) && heights[i] > 0;
    }

    bool changed{};
    for (int y = transitionIntervals + 1; y < last - transitionIntervals; ++y) {
        for (int x = transitionIntervals + 1; x < last - transitionIntervals; ++x) {
            const auto i = HeightTile::sampleIndex(x, y);
            if (!land[i]) continue;
            // Leave the first land knot at the shoreline or a DEM gap intact,
            // then fade in the detail across the next few interior knots.
            int coastDistance = transitionIntervals + 1;
            for (int dy = -transitionIntervals; dy <= transitionIntervals; ++dy) {
                for (int dx = -transitionIntervals; dx <= transitionIntervals; ++dx) {
                    if (!land[HeightTile::sampleIndex(x + dx, y + dy)]) {
                        coastDistance = std::min(coastDistance, std::max(std::abs(dx), std::abs(dy)));
                    }
                }
            }
            const auto weight = transitionWeight(distanceToEdge(x, y) - transitionIntervals) *
                                transitionWeight(coastDistance - 1);
            const auto base = tile.regionalElevations[i];
            const auto elevation = static_cast<std::int16_t>(std::lround(
                std::lerp(static_cast<float>(base), heights[i], weight)));
            if (elevation == base) continue;
            changed = true;
            tile.elevations[i] = elevation;
            tile.regionalElevations[i] = elevation;
        }
    }
    return changed;
}

void refineRegionalLand(HeightTile& tile, const RegionalReliefInputs& anchor, std::stop_token stop) {
    if (std::ranges::none_of(tile.regionalElevations, [](auto height) { return height > 0; })) return;
    for (const auto provider : copernicusSources) {
        for (const auto& source : anchor.rasters | std::views::filter(eligibleLandModifier)) {
            if (stop.stop_requested()) return;
            if (source.provider != provider) continue;
            try {
                if (!applyLandModifier(tile, source.raster, stop)) continue;
                tile.landRefinement = provider == ReliefProvider::copernicus30 ?
                    TerrainLandRefinement::copernicus30 : TerrainLandRefinement::copernicus90;
                return;
            } catch (const std::runtime_error&) {
                // An unavailable land raster leaves the base relief usable.
            }
        }
    }
}

} // namespace

std::shared_ptr<const HeightTile> composeRegionalTerrain(const HeightTile& world, const RegionalReliefInputs& anchor,
                                                        std::stop_token stop) {
    if (anchor.charted || !matchesAnchor(world, anchor)) return {};
    std::exception_ptr error;
    for (const auto& [source, raster] : anchor.rasters | std::views::filter(eligibleDonor)) {
        if (stop.stop_requested()) return {};
        if (rawIdentity(raster) != raster.identity) continue;
        try {
            if (auto tile = composeRegionalRaster(world, raster, source, stop)) {
                if (source == ReliefProvider::gebco) refineRegionalLand(*tile, anchor, stop);
                if (stop.stop_requested()) return {};
                return tile;
            }
        } catch (const std::runtime_error&) {
            if (!error) error = std::current_exception();
        }
    }
    if (error && !stop.stop_requested()) std::rethrow_exception(error);
    return {};
}

} // namespace chart
