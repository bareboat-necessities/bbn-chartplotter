/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/elevation_raster.hpp"
#include "relief/relief_profile.hpp"
#include "relief/raster_sidecars.hpp"
#include "util/gdal_registration.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

#include <cpl_conv.h>
#include <cpl_string.h>
#include <gdal_priv.h>
#include <gdalwarper.h>
#include <ogr_spatialref.h>
#include <vrtdataset.h>

namespace harbor {
namespace {

using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Transform = std::unique_ptr<void, decltype(&GDALDestroyGenImgProjTransformer)>;
using WarpOptions = std::unique_ptr<GDALWarpOptions, decltype(&GDALDestroyWarpOptions)>;

constexpr float missing = std::numeric_limits<float>::quiet_NaN();

std::string lower(std::string_view text) {
    std::string result;
    result.reserve(text.size());
    for (const char character : text) {
        result.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(character))));
    }
    return result;
}

Dataset openRaster(const std::filesystem::path& path) {
    const auto extension = lower(path.extension().string());
    if ((extension != ".tif" && extension != ".tiff" && extension != ".hgt") ||
        !std::filesystem::is_regular_file(path)) {
        throw std::invalid_argument("Expected a local GeoTIFF or SRTM HGT elevation raster at " + path.string());
    }
    chart::registerGdalDrivers();
    constexpr std::array<const char*, 3> drivers{"GTiff", "SRTMHGT", nullptr};
    Dataset raster(static_cast<GDALDataset*>(GDALOpenEx(path.c_str(), GDAL_OF_RASTER, drivers.data(),
                                                        nullptr, nullptr)), &GDALClose);
    if (!raster) {
        throw std::runtime_error("Cannot open elevation raster " + path.string());
    }
    return raster;
}

std::string horizontalWkt(const OGRSpatialReference& reference) {
    OGRSpatialReference horizontal(reference);
    if (horizontal.IsEmpty() || horizontal.StripVertical() != OGRERR_NONE ||
        horizontal.DemoteTo2D(nullptr) != OGRERR_NONE ||
        (!horizontal.IsGeographic() && !horizontal.IsProjected())) {
        throw std::runtime_error("Elevation raster requires a horizontal geographic or projected CRS");
    }
    horizontal.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
    char* wkt = nullptr;
    const auto status = horizontal.exportToWkt(&wkt);
    const std::unique_ptr<char, decltype(&CPLFree)> owned(wkt, &CPLFree);
    if (status != OGRERR_NONE || !owned) {
        throw std::runtime_error("Cannot export horizontal elevation CRS");
    }
    return owned.get();
}

double metresPerUnit(const char* units, const OGRSpatialReference& reference) {
    const auto unit = lower(units ? units : "");
    if (unit.empty() && reference.IsCompound()) {
        const double scale = reference.GetTargetLinearUnits("VERT_CS");
        if (std::isfinite(scale) && scale > 0.0) {
            return scale;
        }
        throw std::runtime_error("Invalid elevation unit in vertical CRS");
    }
    if (unit.empty() || unit == "m" || unit == "meter" || unit == "meters" ||
        unit == "metre" || unit == "metres") {
        return 1.0;
    }
    if (unit == "ft" || unit == "foot" || unit == "feet" || unit == "international foot" ||
        unit == "international feet") {
        return 0.3048;
    }
    if (unit == "ftus" || unit == "us-ft" || unit == "us survey foot" || unit == "us survey feet" ||
        unit == "u.s. survey foot" || unit == "us_survey_foot") {
        return 1200.0 / 3937.0;
    }
    throw std::runtime_error("Unsupported elevation raster height unit: " + unit);
}

std::unique_ptr<VRTDataset> sourceWithMask(GDALRasterBand& elevation, std::array<double, 6>& transform) {
    // The warp core can consume an alpha band. Expose the GDAL validity mask
    // as alpha without materializing the source image or opening an on-disk VRT.
    auto proxy = std::make_unique<VRTDataset>(elevation.GetXSize(), elevation.GetYSize());
    if (GDALSetGeoTransform(proxy.get(), transform.data()) != CE_None ||
        proxy->AddBand(elevation.GetRasterDataType(), nullptr) != CE_None ||
        proxy->AddBand(GDT_Byte, nullptr) != CE_None) {
        throw std::runtime_error("Cannot create elevation source mask");
    }
    auto& samples = static_cast<VRTSourcedRasterBand&>(*proxy->GetRasterBand(1));
    auto& alpha = static_cast<VRTSourcedRasterBand&>(*proxy->GetRasterBand(2));
    if (samples.AddSimpleSource(&elevation) != CE_None ||
        alpha.AddSimpleSource(elevation.GetMaskBand()) != CE_None ||
        alpha.SetColorInterpretation(GCI_AlphaBand) != CE_None) {
        throw std::runtime_error("Cannot apply elevation source mask");
    }
    return proxy;
}

void mergeRaster(const ElevationRaster& source, GDALDataset& target, const std::string& targetWkt,
                 std::vector<float>& scratch, std::vector<float>& elevations, std::stop_token stop) {
    if (!std::isfinite(source.offsetMeters)) {
        throw std::invalid_argument("Elevation raster offset must be finite");
    }
    const auto verifyIdentity = [&] {
        if (source.coverageValue && chart::relief_detail::rawTiffIdentity(source.path) != source.verifiedIdentity) {
            throw ElevationRasterChanged(source.path);
        }
    };
    struct CheckedFile {
        int fd{-1};
        ~CheckedFile() { if (fd >= 0) ::close(fd); }
    } certifiedFile;
    Dataset raster(nullptr, &GDALClose);
    if (source.coverageValue) {
        verifyIdentity();
        certifiedFile.fd = ::open(source.path.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        struct stat held{};
        if (certifiedFile.fd < 0 || ::fstat(certifiedFile.fd, &held) != 0 ||
            !S_ISREG(held.st_mode) || chart::relief_detail::rawTiffIdentity(held) != source.verifiedIdentity) {
            throw ElevationRasterChanged(source.path);
        }
        // Certified TIFFs have no external GDAL files. Open the verified inode,
        // independent of later path replacements or sidecar discovery.
        const auto pinnedPath = "/proc/self/fd/" + std::to_string(certifiedFile.fd);
        const char* drivers[]{"GTiff", nullptr};
        const char* siblings[]{nullptr};
        raster.reset(static_cast<GDALDataset*>(GDALOpenEx(pinnedPath.c_str(), GDAL_OF_RASTER,
                                                         drivers, nullptr, siblings)));
    }
    const bool pinned = static_cast<bool>(raster);
    if (!raster) raster = openRaster(source.path);
    auto* band = raster->GetRasterBand(1);
    const auto bandCount = raster->GetRasterCount();
    const bool hasAlpha = bandCount == 2 && raster->GetRasterBand(2)->GetColorInterpretation() == GCI_AlphaBand;
    const auto* reference = raster->GetSpatialRef();
    std::array<double, 6> transform{}, inverse{};
    if (!band || (bandCount != 1 && !hasAlpha) || GDALDataTypeIsComplex(band->GetRasterDataType()) || !reference ||
        raster->GetGeoTransform(transform.data()) != CE_None ||
        !std::ranges::all_of(transform, [](double value) { return std::isfinite(value); }) ||
        !GDALInvGeoTransform(transform.data(), inverse.data())) {
        throw std::runtime_error("Elevation raster needs a georeferenced real-valued band: " + source.path.string());
    }

    const auto sourceWkt = horizontalWkt(*reference);
    const auto units = metresPerUnit(band->GetUnitType(), *reference);
    int hasScale = 0;
    int hasOffset = 0;
    const auto rawScale = band->GetScale(&hasScale);
    const auto rawOffset = band->GetOffset(&hasOffset);
    const double scale = hasScale ? rawScale : 1.0;
    const double offset = hasOffset ? rawOffset : 0.0;
    if (!std::isfinite(scale) || !std::isfinite(offset)) {
        throw std::runtime_error("Invalid elevation scale or offset in " + source.path.string());
    }
    const bool hasExplicitMask = (band->GetMaskFlags() & (GMF_ALL_VALID | GMF_ALPHA | GMF_NODATA)) == 0;
    const auto maskedRaster = hasExplicitMask ? sourceWithMask(*band, transform) : nullptr;
    std::unique_ptr<VRTDataset> coverage;
    if (pinned && !hasAlpha && !hasExplicitMask && !band->GetOverviewCount()) {
        coverage = std::make_unique<VRTDataset>(band->GetXSize(), band->GetYSize());
        if (coverage->SetSpatialRef(reference) != CE_None || coverage->SetGeoTransform(transform.data()) != CE_None ||
            coverage->AddBand(GDT_Float32, nullptr) != CE_None) {
            throw std::runtime_error("Cannot create elevation coverage grid");
        }
    }
    GDALDataset* warpSource = raster.get();
    if (coverage) warpSource = coverage.get();
    else if (maskedRaster) warpSource = maskedRaster.get();

    // Transform positions only. The source height unit and datum are handled separately.
    Transform reproject(GDALCreateGenImgProjTransformer(warpSource, sourceWkt.c_str(),
        &target, targetWkt.c_str(), false, 0.0, 0), &GDALDestroyGenImgProjTransformer);
    if (!reproject) {
        throw std::runtime_error("Cannot reproject elevation raster " + source.path.string());
    }

    WarpOptions options(GDALCreateWarpOptions(), &GDALDestroyWarpOptions);
    options->hSrcDS = warpSource;
    options->hDstDS = &target;
    options->eResampleAlg = GRA_Bilinear;
    options->nSrcAlphaBand = hasAlpha || hasExplicitMask ? 2 : 0;
    GDALWarpInitDefaultBandMapping(options.get(), 1);
    int hasNoData = 0;
    const double noData = band->GetNoDataValue(&hasNoData);
    GDALWarpInitSrcNoDataReal(options.get(), hasNoData && !coverage ? noData : missing);
    GDALWarpInitDstNoDataReal(options.get(), missing);
    options->papszWarpOptions = CSLSetNameValue(options->papszWarpOptions, "INIT_DEST", "NO_DATA");
    options->pfnTransformer = GDALGenImgProjTransform;
    options->pTransformerArg = reproject.get();
    options->pfnProgress = [](double, const char*, void* data) {
        return static_cast<int>(!static_cast<const std::stop_token*>(data)->stop_requested());
    };
    options->pProgressArg = &stop;

    const auto width = target.GetRasterXSize();
    const auto height = target.GetRasterYSize();
    auto* targetBand = target.GetRasterBand(1);
    GDALWarpOperation operation;
    if (stop.stop_requested()) return;
    const bool warped = targetBand->Fill(missing) == CE_None &&
                        operation.Initialize(options.get()) == CE_None &&
                        operation.ChunkAndWarpImage(0, 0, width, height) == CE_None;
    if (stop.stop_requested()) return;
    if (!warped || targetBand->RasterIO(GF_Read, 0, 0, width, height, scratch.data(),
                                       width, height, GDT_Float32, 0, 0, nullptr) != CE_None) {
        throw std::runtime_error("Cannot sample elevation raster " + source.path.string());
    }
    verifyIdentity();
    if (coverage) chart::relief_profile::count(chart::relief_profile::Counter::coverageWarps);

    for (std::size_t i = 0; i < elevations.size(); ++i) {
        if (i % 256 == 0 && stop.stop_requested()) return;
        if (!std::isfinite(elevations[i]) && std::isfinite(scratch[i])) {
            const double heightMeters = coverage ? *source.coverageValue :
                (scratch[i] * scale + offset) * units + source.offsetMeters;
            if (std::isfinite(heightMeters) && std::abs(heightMeters) <= std::numeric_limits<float>::max()) {
                elevations[i] = static_cast<float>(heightMeters);
            }
        }
    }
}

} // namespace

std::vector<std::filesystem::path> elevationRasterDependencies(const std::filesystem::path& path) {
    const auto raster = openRaster(path);
    CPLStringList files(raster->GetFileList());
    std::vector<std::filesystem::path> dependencies{std::filesystem::absolute(path).lexically_normal()};
    for (int i = 0; i < files.Count(); ++i) {
        auto dependency = std::filesystem::absolute(files[i]).lexically_normal();
        if (!std::filesystem::is_regular_file(dependency)) {
            throw std::runtime_error("Elevation raster dependency is not a local file: " + dependency.string());
        }
        dependencies.push_back(std::move(dependency));
    }
    std::ranges::sort(dependencies);
    const auto duplicates = std::ranges::unique(dependencies);
    dependencies.erase(duplicates.begin(), duplicates.end());
    return dependencies;
}

std::vector<float> sampleElevationRasters(std::span<const ElevationRaster> sources,
                                          const OGRSpatialReference& sceneSrs,
                                          double x0, double z0, double step, int width, int height,
                                          std::stop_token stop) {
    if (width < 1 || height < 1 || !std::isfinite(step) || step <= 0.0 ||
        !std::isfinite(x0) || !std::isfinite(z0)) {
        throw std::invalid_argument("Invalid elevation raster target grid");
    }
    if (stop.stop_requested()) return {};
    const auto count = static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::vector<float> elevations(count, missing);
    if (sources.empty()) {
        return elevations;
    }

    chart::registerGdalDrivers();
    const auto targetWkt = horizontalWkt(sceneSrs);
    auto* memory = GetGDALDriverManager()->GetDriverByName("MEM");
    Dataset target(memory ? memory->Create("", width, height, 1, GDT_Float32, nullptr) : nullptr, &GDALClose);
    // GDAL samples pixel centers. Place each terrain node at the center of its pixel.
    std::array transform{x0 - step * 0.5, step, 0.0, -z0 + step * 0.5, 0.0, -step};
    if (!target || target->SetProjection(targetWkt.c_str()) != CE_None ||
        target->SetGeoTransform(transform.data()) != CE_None ||
        target->GetRasterBand(1)->SetNoDataValue(missing) != CE_None) {
        throw std::runtime_error("Cannot create elevation sampler target grid");
    }

    std::vector<float> scratch(count);
    for (const auto& source : sources) {
        mergeRaster(source, *target, targetWkt, scratch, elevations, stop);
        if (stop.stop_requested()) return {};
    }
    return elevations;
}

} // namespace harbor
