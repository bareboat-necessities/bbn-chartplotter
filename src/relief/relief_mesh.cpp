/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/relief_mesh.hpp"
#include "core/coordinates.hpp"
#include "relief/relief_coast.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_profile.hpp"
#include "terrain/elevation_raster.hpp"
#include "util/cache_file.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <array>
#include <bit>
#include <algorithm>
#include <type_traits>
#include <fstream>
#include <cstring>
#include <charconv>
#include <cstdlib>
#include <gdal_priv.h>
#include <map>
#include <set>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <functional>
#include <cmath>
#include <ogr_spatialref.h>
#include <sys/stat.h>
#include <unistd.h>
#include <thread>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;

constexpr int maxGridIntervals = 128;
constexpr int maxNetCdfDimension = 2048;
constexpr std::uint8_t surveyFeatherDistance = 3;
constexpr std::uint8_t selectedDirectSource = 1;
constexpr std::uint8_t directWaterCoverage = 2;
constexpr float maxElevation = 12'000.0F;
constexpr float missing = std::numeric_limits<float>::quiet_NaN();
constexpr double degree = 3.14159265358979323846 / 180.0;

double mercatorLatitude(double y) {
    return std::atan(std::sinh(y * degree / metersPerDegree)) / degree;
}

// Moves sampled elevations from one datum into the mesh frame, and records
// what the move used. Positions without a transformation are left out.
class DatumNormalizer {
public:
    DatumNormalizer(const ReliefFrame& frame, Bounds tile, double step, int halo, int width)
        : frame_(frame), tile_(tile), step_(step), halo_(halo), width_(width) {}

    // Samples are on the tile's grid, row by row from the north-west corner.
    // withheld, if given, marks the positions of seabed samples left out.
    ReliefProvenance normalize(std::vector<float>& values, const VerticalDatum& datum, std::string source,
                               std::span<const ReliefMaterial> materials, bool chartDepth,
                               std::vector<std::uint8_t>* withheld = nullptr) {
        ReliefProvenance record{std::move(source), datum.id};
        if (datum == frame_.datum) return record;
        const auto& field = separations(datum);
        record.uncertainty = 0;
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (!std::isfinite(values[i])) continue;
            // An inland extension only supports land visualization, even
            // when a regional elevation calls an ENC water cell dry.
            const bool canContinue = !chartDepth && (materials[i] == ReliefMaterial::land ||
                (materials[i] == ReliefMaterial::inferred && values[i] > 0));
            if (!std::isfinite(field.meters[i]) || (field.continued[i] && !canContinue)) {
                if (withheld && values[i] <= 0) (*withheld)[i] = 1;
                values[i] = missing;
                ++record.omitted;
                continue;
            }
            values[i] += field.meters[i];
        }
        return record;
    }

    bool unavailable(const VerticalDatum& datum) {
        if (datum == frame_.datum) return false;
        if (!frame_.model) return true;
        const auto& values = separations(datum).meters;
        return std::ranges::none_of(values, [](float value) { return std::isfinite(value); });
    }

    // Accounts for a normalized sample that a mesh vertex actually used.
    void use(ReliefProvenance& record, const VerticalDatum& datum, std::size_t sample) {
        ++record.used;
        if (datum == frame_.datum) return;
        const auto& field = separations(datum);
        record.uncertainty = std::isnan(record.uncertainty) || std::isnan(field.uncertainty[sample])
                                 ? missing : std::max(record.uncertainty, field.uncertainty[sample]);
        record.continued |= field.continued[sample] != 0;
    }

    // A source no vertex needed still reports whether the model reaches it here.
    void finish(ReliefProvenance& record) const {
        const VerticalDatum datum{record.datum};
        if (datum == frame_.datum) {
            record.status = DatumStatus::identity;
        } else if (record.omitted > 0) {
            record.status = record.used > 0 ? DatumStatus::partial : DatumStatus::unavailable;
        } else if (record.used > 0) {
            record.status = DatumStatus::transformed;
        } else {
            const auto west = tile_.west / metersPerDegree, east = tile_.east / metersPerDegree;
            const auto related = frame_.model && frame_.model->relates(datum, frame_.datum, west,
                mercatorLatitude(tile_.south), east, mercatorLatitude(tile_.north));
            record.status = related ? DatumStatus::transformed : DatumStatus::unavailable;
        }
    }

private:
    struct Field {
        std::vector<float> meters;
        std::vector<float> uncertainty;
        std::vector<std::uint8_t> continued;
    };

    const Field& separations(const VerticalDatum& datum) {
        auto [found, inserted] = fields_.try_emplace(datum.id);
        if (!inserted) return found->second;
        auto& field = found->second;
        const auto count = static_cast<std::size_t>(width_) * width_;
        field.meters.assign(count, missing);
        field.uncertainty.assign(count, missing);
        field.continued.assign(count, 0);
        if (!frame_.model) return field;
        for (int row = 0; row < width_; ++row) {
            const double latitude = mercatorLatitude(tile_.north + (halo_ - row) * step_);
            for (int column = 0; column < width_; ++column) {
                const double longitude = (tile_.west + (column - halo_) * step_) / metersPerDegree;
                const auto separation = frame_.model->separation(datum, frame_.datum, longitude, latitude);
                if (!separation) continue;
                const auto i = static_cast<std::size_t>(row) * width_ + column;
                field.meters[i] = static_cast<float>(separation->meters);
                field.uncertainty[i] = static_cast<float>(separation->uncertainty);
                field.continued[i] = separation->continued;
            }
        }
        return field;
    }

    const ReliefFrame& frame_;
    Bounds tile_;
    double step_;
    int halo_;
    int width_;
    std::map<std::string, Field> fields_;
};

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

void alignEtopoGrid(GDALDataset& input, std::array<double, 6>& transform, double targetLongitude) {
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
    // ERDDAP reports 0..360 longitudes. Use the world copy nearest the target tile.
    const auto center = transform[0] + transform[1] * width * 0.5;
    transform[0] -= std::round((center - targetLongitude) / 360.0) * 360.0;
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
// conversion is a temporary file kept only while one mesh samples it.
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
ConvertedGrid netCdfAsGeoTiff(const fs::path& source, double targetLongitude, std::stop_token stop) {
    registerGdalDrivers();
    const auto identity = fileIdentity(source);
    constexpr std::array<const char*, 2> drivers{"netCDF", nullptr};
    Dataset input(static_cast<GDALDataset*>(GDALOpenEx(source.c_str(), GDAL_OF_RASTER,
                  drivers.data(), nullptr, nullptr)), &GDALClose);
    auto* tiff = GetGDALDriverManager()->GetDriverByName("GTiff");
    std::array<double, 6> transform{};
    if (!input || !tiff || input->GetRasterCount() != 1 ||
        input->GetRasterXSize() > maxNetCdfDimension || input->GetRasterYSize() > maxNetCdfDimension ||
        input->GetGeoTransform(transform.data()) != CE_None) {
        throw std::runtime_error("Invalid NetCDF relief grid " + source.string());
    }
    const bool geographic = !input->GetSpatialRef() || input->GetSpatialRef()->IsGeographic();
    if (geographic) alignEtopoGrid(*input, transform, targetLongitude);

    // The world copy chosen for the target also selects the converted file.
    const auto suffix = ".x" + std::to_string(std::llround(transform[0] * 1e6)) + ".tif";
    auto output = source;
    output += "." + identity + suffix;
    std::error_code error;
    if (fs::is_regular_file(output, error)) return {output, false};
    // A read-only cache converts into the system temporary directory for each mesh.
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

// Match the diagonal and area-weighted face normals in Experiment 1's Surface.
// The halo gives each boundary vertex the same incident faces as the next tile.
using Face = std::array<std::uint32_t, 3>;

struct ElevationGrid {
    int width;
    double step;
    std::vector<float> elevation; // Drawn: the coastline at nominal zero.
    std::vector<float> physical;  // In the frame; NaN without a source.
    std::vector<float> dry;
    std::vector<float> drawnDry;  // Includes native DEM preview where physical land height is unavailable.
    std::vector<float> wet;
    // Charted water whose seabed a source has but the frame cannot express.
    std::vector<std::uint8_t> withheld;
    std::vector<ReliefMaterial> material;
    std::vector<float> classification;

    std::uint32_t index(int x, int y) const { return static_cast<std::uint32_t>(y * width + x); }

    std::array<Face, 2> faces(int x, int y) const {
        const auto nw = index(x, y);
        const auto ne = index(x + 1, y);
        const auto sw = index(x, y + 1);
        const auto se = index(x + 1, y + 1);
        return {{Face{nw, sw, ne}, Face{ne, sw, se}}};
    }

    bool available(Face face) const {
        return std::ranges::all_of(face, [&](auto vertex) { return std::isfinite(elevation[vertex]); });
    }

    float interpolate(Point point, ReliefMaterial kind, bool classify = false) const {
        const auto& values = classify ? classification : kind == ReliefMaterial::land ?
                             (drawnDry.empty() ? dry : drawnDry) :
                             kind == ReliefMaterial::water ? wet : elevation;
        const double x = std::clamp(point.x / step + (width - 1) * 0.5, 0.0, width - 1.0);
        const double y = std::clamp((width - 1) * 0.5 - point.y / step, 0.0, width - 1.0);
        const int col = std::min(static_cast<int>(x), width - 2);
        const int row = std::min(static_cast<int>(y), width - 2);
        const double fx = x - col, fy = y - row;
        const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        const std::array indices{index(col, row), index(col + 1, row), index(col, row + 1), index(col + 1, row + 1)};
        double height = 0, weight = 0;
        for (std::size_t i = 0; i < indices.size(); ++i) {
            if (const float value = values[indices[i]]; std::isfinite(value)) {
                height += weights[i] * value;
                weight += weights[i];
            }
        }
        if (weight > 0) return static_cast<float>(height / weight);
        // Withheld seabed stays missing; other charted areas without a height are at nominal zero.
        const bool withheldSeabed = kind == ReliefMaterial::water && std::ranges::any_of(indices, [&](auto i) {
            return withheld[i] != 0;
        });
        return withheldSeabed ? missing : 0.0F;
    }

    // The physical elevation for this material, NaN where no source has one.
    float interpolatePhysical(Point point, ReliefMaterial kind) const {
        const auto& values = kind == ReliefMaterial::land ? dry :
                             kind == ReliefMaterial::water ? wet : physical;
        const double x = std::clamp(point.x / step + (width - 1) * 0.5, 0.0, width - 1.0);
        const double y = std::clamp((width - 1) * 0.5 - point.y / step, 0.0, width - 1.0);
        const int col = std::min(static_cast<int>(x), width - 2);
        const int row = std::min(static_cast<int>(y), width - 2);
        const double fx = x - col, fy = y - row;
        const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        const std::array indices{index(col, row), index(col + 1, row), index(col, row + 1), index(col + 1, row + 1)};
        double height = 0, weight = 0;
        for (std::size_t i = 0; i < indices.size(); ++i) {
            if (const float value = values[indices[i]]; std::isfinite(value)) {
                height += weights[i] * value;
                weight += weights[i];
            }
        }
        return weight > 0 ? static_cast<float>(height / weight) : missing;
    }
};

// The drawn height of a charted land or water position. The charted
// coastline is drawn at nominal zero, a presentation convention: physical
// elevations keep their own values. Land tapers to the coastline over one
// grid step; the seabed is drawn as measured up to the coastline itself, so
// valid shallow and drying geometry is never flattened. Withheld seabed
// (NaN) stays missing off the coastline, so the mesh leaves it out rather
// than draw it at chart datum.
float coastalHeight(float height, const ReliefCoast& coast, Point position, double step, ReliefMaterial material) {
    if (height == 0 || (!std::isfinite(height) && material != ReliefMaterial::water)) return 0.0F;
    const auto distance = coast.shorelineDistance(position, step);
    if (material == ReliefMaterial::water) return distance <= step * 1e-4 ? 0.0F : height;
    const auto fraction = distance / step;
    const auto weight = fraction * fraction * (3 - 2 * fraction);
    return static_cast<float>(height * weight);
}

std::vector<std::uint8_t> surveyCoverageDistance(std::span<const float> elevations, int width,
                                                 std::stop_token stop) {
    if (elevations.empty()) return {};
    std::vector<std::uint8_t> distances(elevations.size());
    bool hasMissingSamples = false;
    std::ranges::transform(elevations, distances.begin(), [&](float height) -> std::uint8_t {
        if (std::isfinite(height)) return surveyFeatherDistance;
        hasMissingSamples = true;
        return 0;
    });
    if (!hasMissingSamples) return distances;
    const std::span grid(distances);
    const auto pass = [&](int first, int end, int advance) {
        for (int y = first; y != end; y += advance) {
            if (stop.stop_requested()) return;
            auto row = grid.subspan(static_cast<std::size_t>(y) * width, width);
            const auto adjacent = y == first ? std::span<std::uint8_t>{} :
                grid.subspan(static_cast<std::size_t>(y - advance) * width, width);
            for (int x = first; x != end; x += advance) {
                if (row[x] <= 1) continue;
                auto best = x == first ? surveyFeatherDistance : row[x - advance];
                if (!adjacent.empty()) {
                    best = std::min(best, adjacent[x]);
                    if (x > 0) best = std::min(best, adjacent[x - 1]);
                    if (x + 1 < width) best = std::min(best, adjacent[x + 1]);
                }
                row[x] = std::min(row[x], static_cast<std::uint8_t>(best + 1));
            }
        }
    };
    // The capped chessboard distance needs two neighboring samples in each
    // direction. This applies to the one-ring normal stencil as well.
    pass(0, width, 1);
    pass(width - 1, -1, -1);
    return distances;
}

ElevationGrid sample(Bounds tile, const ReliefFrame& frame, std::span<const ReliefRaster> rasters, int intervals,
                     std::stop_token stop, const ReliefCoast& coast, const std::vector<bool>& cut,
                     std::vector<ReliefProvenance>& provenance) {
    const auto step = (tile.east - tile.west) / intervals;
    const bool modulate = std::ranges::any_of(rasters, [](const ReliefRaster& source) {
        return source.kind == ReliefRasterKind::encDepth;
    }) && std::ranges::any_of(rasters, [](const ReliefRaster& source) {
        return source.kind == ReliefRasterKind::regional && !source.landOnly;
    });
    const bool featherMarine = std::ranges::any_of(rasters, [](const ReliefRaster& source) {
        return isMarinePreview(source.nativePreview);
    });
    // Normals use one ring beyond the visible tile. Its marine blend can
    // depend on the next two rings, while chart curvature needs only one.
    const int halo = featherMarine ? surveyFeatherDistance : modulate ? 2 : 1;
    const int width = intervals + 1 + halo * 2;
    const auto count = static_cast<std::size_t>(width) * width;
    std::vector<ReliefMaterial> material(count, ReliefMaterial::inferred);
    const auto position = [step, halo, intervals](int x, int y) {
        return Point{(x - halo - intervals * 0.5) * step, (intervals * 0.5 + halo - y) * step};
    };
    const auto cell = [&](int x, int y) {
        return cut[static_cast<std::size_t>(y) * intervals + x];
    };
    if (!coast.empty()) {
        for (int y = 0; y < width; ++y) {
            if (stop.stop_requested()) return {};
            for (int x = 0; x < width; ++x) {
                const int col = x - halo, row = y - halo;
                const auto i = static_cast<std::size_t>(y) * width + x;
                // A horizontal grid edge can only cross a ring in a square
                // touching the edge. Reuse the previous classification elsewhere.
                const bool reuse = !cut.empty() && col > 0 && col <= intervals && row > 0 && row < intervals &&
                                   !cell(col - 1, row - 1) && !cell(col - 1, row);
                material[i] = reuse ? material[i - 1] : coast.materialAt(position(x, y));
            }
        }
    }
    const bool hasNonWaterSamples = !coast.empty() && std::ranges::any_of(material, [](ReliefMaterial kind) {
        return kind != ReliefMaterial::water;
    });
    std::vector<float> regional(count, missing);
    std::vector<float> land(count, missing);
    std::vector<float> surveyedLand(count, missing);
    std::vector<float> charted(count, missing);
    std::vector<float> landPreview;
    std::vector<float> nativeRegional, nativeSurvey, nativeEstimate;
    std::vector<std::uint8_t> nativeRegionalDirect, nativeCoastal;
    std::vector<std::uint8_t> withheldSeabed(count, 0);
    // Source-space values keep the inferred shoreline independent of the
    // physical datum shift and interpolate through triangles.
    std::vector<float> regionalOriginal(count, missing);
    std::vector<float> sourceOriginal;
    std::vector<const ReliefRaster*> regionalSource(modulate ? count : 0);
    std::vector<const ReliefRaster*> chartSource(modulate ? count : 0);
    std::size_t missingSurface = count;
    std::size_t missingLand = count;
    std::size_t missingSurveyedLand = count;
    std::size_t missingCharted = count;
    const auto webMercator = spatialReference(3857);
    DatumNormalizer normalizer(frame, tile, step, halo, width);
    provenance.resize(rasters.size());
    for (std::size_t r = 0; r < rasters.size(); ++r) {
        const auto& source = rasters[r];
        auto& record = provenance[r];
        record = {source.source.empty() ? source.path.filename().string() : source.source, source.datum.id};
        if (stop.stop_requested()) return {};
        const bool encoded = source.kind == ReliefRasterKind::encDepth;
        const bool landDem = source.kind == ReliefRasterKind::landDem;
        const bool landOnly = !encoded && (landDem || source.landOnly);
        const bool knownDatum = source.datum.known();
        const bool nativePreview = source.nativePreview != ReliefNativePreview::none;
        const bool estimated = source.nativePreview == ReliefNativePreview::estimatedCoastalWater;
        const bool canPreview = !encoded && !estimated && hasNonWaterSamples && (knownDatum || landDem) &&
            source.coverage != ReliefRasterCoverage::nonPositive;
        auto& remaining = encoded ? missingCharted : landDem ? missingSurveyedLand : landOnly ? missingLand : missingSurface;
        if (!encoded && missingCharted == 0 && (landOnly || !modulate)) continue;
        if (remaining == 0) continue;
        std::optional<ConvertedGrid> converted;
        if (source.path.extension() == ".nc") {
            const relief_profile::Scope timer(relief_profile::Stage::meshNetcdf);
            converted.emplace(netCdfAsGeoTiff(source.path, tile.center().x / metersPerDegree, stop));
        }
        const auto& path = converted ? converted->path() : source.path;
        if (stop.stop_requested()) return {};
        // Without a datum transformation, a coverage-only warp can preserve
        // the valid footprint and seabed sign. Dry land preview needs the DEM heights.
        std::optional<float> coverageValue;
        const bool knownSign = source.coverage == ReliefRasterCoverage::positive ||
                               source.coverage == ReliefRasterCoverage::nonPositive;
        if (!encoded && !nativePreview && !canPreview && source.coverage != ReliefRasterCoverage::unchecked && (landOnly || knownSign) &&
            normalizer.unavailable(source.datum)) {
            coverageValue = source.coverage == ReliefRasterCoverage::positive ? 1.0F : 0.0F;
        }
        const std::array input{harbor::ElevationRaster{path, 0.0, coverageValue, source.identity}};
        auto elevations = harbor::sampleElevationRasters(input, webMercator, tile.west - halo * step,
            -(tile.north + halo * step), step, width, width, stop);
        if (stop.stop_requested()) return {};
        const auto direct = source.gebcoTypes && featherMarine ?
            sampleGebcoDirectCells(source.path, *source.gebcoTypes,
                {tile.west - halo * step, tile.north + halo * step}, step, width, stop) :
            std::vector<std::uint8_t>{};
        if (stop.stop_requested()) return {};
        if (encoded && !source.footprint.empty()) {
            // Accept a warped value only in this source's exact geometry.
            // Applying the polygon to native raster cells alone leaks values
            // when GDAL resamples a cropped or narrow datum region.
            const auto wkb = readWholeFile(source.footprint, 8U << 20);
            const std::array masks{ReliefSurfaceMask{wkb, {}}};
            const ReliefCoast support(tile, masks, stop, false);
            for (int y = 0; y < width; ++y) {
                if (stop.stop_requested()) return {};
                for (int x = 0; x < width; ++x) {
                    auto& value = elevations[static_cast<std::size_t>(y) * width + x];
                    if (std::isfinite(value) && support.materialAt(position(x, y)) != ReliefMaterial::land) value = missing;
                }
            }
        }
        relief_profile::count(relief_profile::Counter::rasterSamples);
        sourceOriginal.assign(elevations.begin(), elevations.end());
        // Express the samples in the frame before any comparison, fusion or
        // classification.
        {
            const relief_profile::Scope timer(relief_profile::Stage::meshDatum);
            record = normalizer.normalize(elevations, source.datum, record.source, material, encoded,
                                          landOnly || estimated ? nullptr : &withheldSeabed);
        }
        auto& target = encoded ? charted : landDem ? surveyedLand : landOnly ? land : regional;
        for (std::size_t i = 0; i < count; ++i) {
            const float value = estimated ? missing : elevations[i];
            if (nativePreview && !std::isfinite(value) && material[i] == ReliefMaterial::inferred &&
                !std::isfinite(regional[i]) && std::abs(sourceOriginal[i]) <= maxElevation) {
                const bool survey = isSurveyPreview(source.nativePreview);
                const bool coastal = source.nativePreview == ReliefNativePreview::surveyedCoastalWater;
                const float cutoff = coastal || estimated ? -2.0F : -20.0F;
                // Keep native survey and optical footprints separate. Their
                // overlapping water samples carry different source evidence.
                const bool waterPreview = sourceOriginal[i] < cutoff && (!estimated || sourceOriginal[i] >= -30.0F);
                if ((!survey && !estimated) || waterPreview) {
                    auto& draft = estimated ? nativeEstimate : survey ? nativeSurvey : nativeRegional;
                    if (draft.empty()) draft.assign(count, missing);
                    if (!survey && !estimated && !direct.empty() && direct[i]) {
                        if (nativeRegionalDirect.empty()) nativeRegionalDirect.assign(count, 0);
                        // Survey coverage still protects against optical estimates when a
                        // higher-priority regional model already supplied the visual baseline.
                        if (sourceOriginal[i] < 0) nativeRegionalDirect[i] |= directWaterCoverage;
                        if (!std::isfinite(draft[i])) nativeRegionalDirect[i] |= selectedDirectSource;
                    }
                    if (!std::isfinite(draft[i])) {
                        draft[i] = sourceOriginal[i];
                        if (coastal) {
                            if (nativeCoastal.empty()) nativeCoastal.assign(count, 0);
                            nativeCoastal[i] = 1;
                        }
                    }
                }
            }
            // Keep a dry visual surface when the model cannot transform the DEM.
            // An unverified land DEM can contribute only inside an ENC land mask.
            if (canPreview && !std::isfinite(value) && sourceOriginal[i] > 0 && sourceOriginal[i] <= maxElevation &&
                material[i] != ReliefMaterial::water && (knownDatum || material[i] == ReliefMaterial::land)) {
                if (landPreview.empty()) landPreview.assign(count, missing);
                if (!std::isfinite(landPreview[i])) landPreview[i] = sourceOriginal[i];
            }
            // A land polygon is stronger evidence than a wet sample from
            // its own resampled grid or from a less detailed chart.
            if (encoded && material[i] == ReliefMaterial::land) continue;
            if (!std::isfinite(target[i]) && std::abs(value) <= maxElevation && (!landOnly || sourceOriginal[i] >= 0)) {
                target[i] = value;
                if (&target == &regional) regionalOriginal[i] = sourceOriginal[i];
                if (modulate && !landOnly) (encoded ? chartSource : regionalSource)[i] = &source;
                normalizer.use(record, source.datum, i);
                --remaining;
            }
        }
    }
    const auto chartDepth = [&](std::size_t i) {
        if (std::isfinite(charted[i])) {
            // Compare curvature, not heights, so vertical datum offsets
            // cancel. Only adjust wholly submerged overlapping neighborhoods.
            // Encoded soundings, contours and shoal constraints pin the mesh later.
            if (!modulate || !(charted[i] < 0 && regional[i] < 0)) return charted[i];
            const auto water = [](float value) { return std::isfinite(value) && value < 0; };
            double correction = 0;
            for (const auto neighbor : {i - 1, i + 1, i - width, i + width}) {
                if (!water(charted[neighbor]) || !water(regional[neighbor])) return charted[i];
                // A stencil spanning two files might pick up a datum seam.
                if (chartSource[neighbor] != chartSource[i] || regionalSource[neighbor] != regionalSource[i]) {
                    return charted[i];
                }
                correction += (static_cast<double>(regional[i]) - regional[neighbor]) -
                              (static_cast<double>(charted[i]) - charted[neighbor]);
            }
            const auto limit = std::min(1.5, -static_cast<double>(charted[i]) * 0.25);
            return charted[i] + static_cast<float>(std::clamp(correction * 0.35 / 4.0, -limit, limit));
        }
        return missing;
    };
    for (auto& record : provenance) {
        normalizer.finish(record);
        relief_profile::count(record.status == DatumStatus::identity ? relief_profile::Counter::datumIdentity :
                              record.status == DatumStatus::unavailable ? relief_profile::Counter::datumUnavailable :
                              relief_profile::Counter::datumNormalized);
    }
    const int gridWidth = intervals + 3;
    ElevationGrid grid{};
    grid.width = gridWidth;
    grid.step = step;
    const bool hasLandPreview = !landPreview.empty();
    const auto surveyDistance = surveyCoverageDistance(nativeSurvey, width, stop);
    const auto estimateDistance = surveyCoverageDistance(nativeEstimate, width, stop);
    if (stop.stop_requested()) return {};
    const auto marinePreview = [](std::span<const float> samples, std::span<const std::uint8_t> distance,
                                  std::size_t i, float baseline, bool protectBaseline) {
        if (samples.empty() || !std::isfinite(samples[i])) return baseline;
        // Keep isolated or partial faces available to the world draft when
        // the input rasters lack a continuous fallback beneath them.
        if (!std::isfinite(baseline)) return distance[i] > 1 ? samples[i] : baseline;
        const auto coverage = static_cast<float>(distance[i]) / surveyFeatherDistance;
        auto weight = coverage * coverage * (3.0F - 2.0F * coverage);
        // A direct GEBCO source carries more evidence than mixed or predicted
        // cells at the edge of a regional survey. Source type never changes
        // datum authority, and complete regional coverage still wins.
        if (protectBaseline) weight *= weight;
        return std::lerp(baseline, samples[i], weight);
    };
    const auto gridSize = static_cast<std::size_t>(gridWidth) * gridWidth;
    grid.elevation.reserve(gridSize);
    grid.physical.reserve(gridSize);
    grid.material.reserve(gridSize);
    grid.classification.reserve(gridSize);
    if (!coast.empty()) {
        grid.dry.reserve(gridSize);
        if (hasLandPreview) grid.drawnDry.reserve(gridSize);
        grid.wet.reserve(gridSize);
        grid.withheld.reserve(gridSize);
    }
    for (int y = halo - 1; y <= intervals + halo + 1; ++y) {
        if (stop.stop_requested()) return {};
        for (int x = halo - 1; x <= intervals + halo + 1; ++x) {
            const auto i = static_cast<std::size_t>(y) * width + x;
            const auto depth = chartDepth(i);
            const auto kind = material[i];
            float height = regional[i];
            auto classification = regionalOriginal[i];
            float physical = height;
            if (kind == ReliefMaterial::inferred) {
                const auto draft = nativeRegional.empty() ? missing : nativeRegional[i];
                if (!std::isfinite(height) && std::isfinite(draft)) {
                    height = classification = draft;
                    physical = missing;
                }
                const auto direct = nativeRegionalDirect.empty() ? 0 : nativeRegionalDirect[i];
                const auto baseline = height;
                if (!std::isfinite(physical) && !(direct & directWaterCoverage) && !(baseline >= -2.0F)) {
                    const auto estimated = marinePreview(nativeEstimate, estimateDistance, i, baseline, false);
                    if (std::isfinite(estimated)) height = classification = estimated;
                }
                const float surveyCutoff = !nativeCoastal.empty() && nativeCoastal[i] ? -2.0F : -20.0F;
                const auto surveyed = baseline >= surveyCutoff ? height :
                    marinePreview(nativeSurvey, surveyDistance, i, height, (direct & selectedDirectSource) != 0);
                if (std::isfinite(surveyed) && surveyed != height) {
                    // Only the display uses heights from an incompatible survey.
                    height = classification = surveyed;
                }
            }
            const bool inferredLand = !std::isfinite(classification) || classification >= 0;
            if (std::isfinite(depth)) {
                height = physical = depth;
                classification = -std::abs(depth);
            } else if (std::isfinite(surveyedLand[i]) && (surveyedLand[i] > 0 || inferredLand)) {
                height = physical = surveyedLand[i];
                classification = std::abs(height);
            } else if (std::isfinite(land[i]) && inferredLand) {
                height = physical = land[i];
                classification = std::abs(height);
            }
            const auto preview = hasLandPreview ? landPreview[i] : missing;
            if (!std::isfinite(height) && std::isfinite(preview)) {
                height = preview;
                classification = preview;
            }
            if (!coast.empty()) {
                const auto dry = kind == ReliefMaterial::water ? missing :
                    std::isfinite(surveyedLand[i]) ? surveyedLand[i] :
                    std::isfinite(land[i]) ? land[i] :
                    std::isfinite(regional[i]) && inferredLand ? regional[i] : missing;
                const auto drawnDry = std::isfinite(dry) ? dry : preview;
                const auto wet = kind == ReliefMaterial::land ? missing : std::isfinite(depth) ? depth :
                    std::isfinite(regional[i]) && regionalOriginal[i] <= 0 ? regional[i] : missing;
                grid.dry.push_back(dry);
                if (hasLandPreview) grid.drawnDry.push_back(drawnDry);
                grid.wet.push_back(wet);
                const bool withheld = kind == ReliefMaterial::water && !std::isfinite(wet) && withheldSeabed[i];
                grid.withheld.push_back(withheld);
                if (kind != ReliefMaterial::inferred) {
                    const int col = x - halo, row = y - halo;
                    const bool nearCoast = cut.empty() || col <= 0 || col >= intervals || row <= 0 || row >= intervals ||
                        cell(col - 1, row - 1) || cell(col, row - 1) || cell(col - 1, row) || cell(col, row);
                    const float elevation = kind == ReliefMaterial::land ? dry : wet;
                    physical = elevation;
                    // A charted area without any elevation is drawn at nominal
                    // zero. Seabed a source has but the frame cannot express is
                    // left out of the mesh: drawn at zero it would read as
                    // charted ground at the sounding datum.
                    const auto displayElevation = kind == ReliefMaterial::land ? drawnDry : wet;
                    const float drawn = std::isfinite(displayElevation) || withheld ? displayElevation : 0.0F;
                    height = nearCoast ? coastalHeight(drawn, coast, position(x, y), step, kind) : drawn;
                }
            }
            grid.material.push_back(kind);
            grid.classification.push_back(classification);
            grid.elevation.push_back(height);
            grid.physical.push_back(physical);
        }
    }
    return grid;
}

using Normal = std::array<double, 3>;

std::vector<Normal> normals(const ElevationGrid& grid, std::stop_token stop) {
    std::vector<Normal> result(grid.elevation.size());
    for (int y = 0; y + 1 < grid.width; ++y) {
        if (stop.stop_requested()) return {};
        for (int x = 0; x + 1 < grid.width; ++x) {
            for (const auto face : grid.faces(x, y)) {
                if (!grid.available(face)) continue;
                const auto [a, b, c] = face;
                const auto offset = [&](std::uint32_t i) -> Normal {
                    const auto index = static_cast<int>(i);
                    const auto origin = static_cast<int>(a);
                    return {(index % grid.width - origin % grid.width) * grid.step,
                            (origin / grid.width - index / grid.width) * grid.step,
                            grid.elevation[i] - static_cast<double>(grid.elevation[a])};
                };
                const auto [bx, by, bz] = offset(b);
                const auto [cx, cy, cz] = offset(c);
                const Normal normal{by * cz - bz * cy, bz * cx - bx * cz, bx * cy - by * cx};
                for (const auto vertex : face) {
                    for (std::size_t axis = 0; axis < normal.size(); ++axis) result[vertex][axis] += normal[axis];
                }
            }
        }
    }
    return result;
}

// The original grid and every replacement triangle respect the SW-NE
// diagonal of a block. On each side, subtract its corner plane. Every
// interpolated residual in either mesh is bounded by the grid's lowest and
// highest residual on that side, even where finer triangle edges cross.
struct OffshoreBlock {
    int x, y, size;

    bool fits(const ElevationGrid& grid, bool cropped) const {
        const auto height = [&](int dx, int dy) { return grid.elevation[grid.index(x + dx + 1, y + dy + 1)]; };
        const double nw = height(0, 0), ne = height(size, 0), sw = height(0, size), se = height(size, size);
        const double dxNorth = (ne - nw) / size, dyWest = (sw - nw) / size;
        const double dxSouth = (se - sw) / size, dyEast = (se - ne) / size;
        double low[2]{}, high[2]{}, minimum = nw, maximum = nw;
        const auto include = [&](int side, double residual) {
            low[side] = std::min(low[side], residual);
            high[side] = std::max(high[side], residual);
        };
        for (int row = 0; row <= size; ++row) {
            const double nwBase = nw + row * dyWest, seBase = se + (row - size) * dyEast;
            for (int col = 0; col <= size; ++col) {
                const double value = height(col, row);
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
                // Cropping the block to leave the dense perimeter collar can
                // change its diagonal. Certify the entire block against one plane.
                if (cropped || col + row <= size) include(0, value - (nwBase + col * dxNorth));
                if (!cropped && col + row >= size) include(1, value - (seBase + (col - size) * dxSouth));
            }
            // The relief vertex shader compresses height before interpolation.
            // For screen height H, C=H*heightLimitFraction/2 and depth d, its
            // projected slope is at most C/d pixels per metre at any zoom:
            // u*exp(1-u) <= 1 beyond the compression knee. Its curvature is
            // at most (4/e)*C/d^2. Linear interpolation of this concave
            // function adds at most curvature*range^2/8 over a triangle.
            // Both meshes have interpolation errors of the same sign. At
            // the one-metre height-limit floor all these deep vertices saturate.
            constexpr double screenHeight = 4320.0;
            constexpr double screenFactor = screenHeight * ReliefProjection::heightLimitFraction / 2;
            const double depth = -maximum, range = maximum - minimum;
            const double interpolationError = std::max(high[0] - low[0], high[1] - low[1]);
            const double curvatureAllowance = (1.5 / 8) * range * range / depth;
            if (interpolationError > 30 || interpolationError + curvatureAllowance > depth / screenFactor) {
                return false;
            }
        }
        return true;
    }

};

struct OffshorePatch {
    int west, north, east, south;

    template<class Visit>
    void perimeter(Visit visit) const {
        for (int y = north; y < south; ++y) visit(west, y);
        for (int x = west; x < east; ++x) visit(x, south);
        for (int y = south; y > north; --y) visit(east, y);
        for (int x = east; x > west; --x) visit(x, north);
    }
};

// Mark the corners of all accepted blocks before triangulating. Neighboring
// leaves then use identical breakpoints along their common edge regardless of
// their sizes. The entire tile perimeter keeps the dense mesh's original knots.
template<class AddVertex>
bool triangulateOffshore(ReliefMesh& mesh, const ElevationGrid& grid,
                        AddVertex&& addVertex, std::stop_token stop) {
    const int n = grid.width - 3, stride = n + 1;
    if (n < 4 || n % 2 != 0) return false;
    auto index = [stride](int x, int y) { return y * stride + x; };
    std::vector<std::uint8_t> corner(stride * stride);
    std::vector<OffshorePatch> leaves;
    const auto addPatch = [&](int west, int north, int east, int south) {
        leaves.push_back({west, north, east, south});
        corner[index(west, north)] = corner[index(east, north)] = 1;
        corner[index(west, south)] = corner[index(east, south)] = 1;
    };
    // A neighbor can impose new elevations along a shared edge during stitching.
    // Keep exactly the original triangles for the first row of cells, so the
    // change cannot propagate along a long fan into the interior.
    for (int i = 0; i < n; ++i) {
        addPatch(i, 0, i + 1, 1);
        addPatch(i, n - 1, i + 1, n);
        if (i > 0 && i < n - 1) {
            addPatch(0, i, 1, i + 1);
            addPatch(n - 1, i, n, i + 1);
        }
    }
    const auto partition = [&](auto&& self, OffshoreBlock block) -> void {
        if (stop.stop_requested()) return;
        const auto [x, y, size] = block;
        const int west = std::max(1, x), east = std::min(n - 1, x + size);
        const int north = std::max(1, y), south = std::min(n - 1, y + size);
        if (west >= east || north >= south) return;
        const bool cropped = east - west != size || south - north != size;
        if (size > 1 && !block.fits(grid, cropped)) {
            const int half = size / 2;
            self(self, {x, y, half});
            self(self, {x + half, y, half});
            self(self, {x, y + half, half});
            self(self, {x + half, y + half, half});
            return;
        }
        if (east - west == 1 || south - north == 1) {
            for (int row = north; row < south; ++row) {
                for (int col = west; col < east; ++col) addPatch(col, row, col + 1, row + 1);
            }
        } else {
            addPatch(west, north, east, south);
        }
    };
    // Some zoom levels use a 48- or 96-interval grid. Cover those with
    // equally sized dyadic roots, preserving their true extent and spacing.
    const int root = 1 << std::countr_zero(static_cast<unsigned>(n));
    for (int y = 0; y < n; y += root) {
        for (int x = 0; x < n; x += root) partition(partition, {x, y, root});
    }
    // Keep the regular mesh and its compact regular encoding when little
    // would be removed, as on rugged seabed at overview zooms.
    const auto triangleLimit = static_cast<std::size_t>(n * n * 2) * 9 / 10;
    if (stop.stop_requested() || 2 * leaves.size() > triangleLimit) return false;
    std::size_t triangles = 0;
    for (const auto& block : leaves) {
        if (block.east - block.west == 1) {
            triangles += 2;
            continue;
        }
        unsigned edgeKnots = 0;
        block.perimeter([&](int x, int y) { edgeKnots += corner[index(x, y)] == 1; });
        triangles += edgeKnots == 4 ? 2 : edgeKnots;
        if (edgeKnots > 4) corner[index((block.west + block.east) / 2, (block.north + block.south) / 2)] = 2;
    }
    if (triangles > triangleLimit || stop.stop_requested()) return false;

    const auto vertexCount = std::ranges::count_if(corner, [](auto mark) { return mark != 0; });
    mesh.vertices.reserve(vertexCount);
    mesh.physical.reserve(vertexCount);
    mesh.indices.reserve(triangles * 3);
    std::vector<std::uint32_t> remap(corner.size());
    for (int y = 0; y <= n; ++y) {
        if (stop.stop_requested()) return false;
        for (int x = 0; x <= n; ++x) {
            if (corner[index(x, y)]) remap[index(x, y)] = addVertex(x + 1, y + 1);
        }
    }
    const auto vertex = [&](int x, int y) { return remap[index(x, y)]; };
    for (const auto& block : leaves) {
        if (stop.stop_requested()) return false;
        const auto [west, north, east, south] = block;
        const int middle = index((west + east) / 2, (north + south) / 2);
        if (east - west == 1 || corner[middle] != 2) {
            const auto nw = vertex(west, north), sw = vertex(west, south);
            const auto ne = vertex(east, north), se = vertex(east, south);
            mesh.indices.insert(mesh.indices.end(), {nw, sw, ne, ne, sw, se});
        } else {
            const auto center = remap[middle];
            auto previous = vertex(west, north);
            block.perimeter([&](int i, int j) {
                if (corner[index(i, j)] != 1 || (i == west && j == north)) return;
                const auto next = vertex(i, j);
                mesh.indices.insert(mesh.indices.end(), {center, previous, next});
                previous = next;
            });
            mesh.indices.insert(mesh.indices.end(), {center, previous, vertex(west, north)});
        }
    }
    return true;
}

Face meshFace(const ElevationGrid& grid, Face face) {
    const auto width = static_cast<std::uint32_t>(grid.width);
    for (auto& i : face) i = (i / width - 1) * (width - 2) + (i % width - 1);
    return face;
}

double cross(Point a, Point b) {
    return a.x * b.y - a.y * b.x;
}

std::optional<std::pair<Point, Point>> clippedLine(const ReliefContourSegment& segment, Point origin,
                                                    double half) {
    const Point start{std::remainder(segment.start.x - origin.x, worldWidth), segment.start.y - origin.y};
    const Point offset{std::remainder(segment.end.x - segment.start.x, worldWidth), segment.end.y - segment.start.y};
    if (!std::isfinite(start.x) || !std::isfinite(start.y) || !std::isfinite(offset.x) ||
        !std::isfinite(offset.y) || (offset.x == 0 && offset.y == 0)) return std::nullopt;

    double first = 0, last = 1;
    const auto axis = [&](double coordinate, double delta) {
        if (delta == 0) return std::abs(coordinate) <= half;
        const auto [a, b] = std::minmax({(-half - coordinate) / delta, (half - coordinate) / delta});
        first = std::max(first, a);
        last = std::min(last, b);
        return first < last;
    };
    if (!axis(start.x, offset.x) || !axis(start.y, offset.y) || first >= last) return std::nullopt;
    return std::pair{Point{start.x + offset.x * first, start.y + offset.y * first},
                     Point{start.x + offset.x * last, start.y + offset.y * last}};
}

constexpr std::size_t maxShorelineVertices = 200'000;

void appendShorelines(ReliefMesh& mesh, std::span<const ReliefContourSegment> shorelines,
                      std::stop_token stop) {
    const double half = (mesh.bounds.east - mesh.bounds.west) * 0.5;
    for (const auto& shoreline : shorelines) {
        if (stop.stop_requested() || mesh.shorelines.size() >= maxShorelineVertices) return;
        if (const auto line = clippedLine(shoreline, mesh.origin, half)) {
            const auto [start, end] = *line;
            mesh.shorelines.push_back({static_cast<float>(start.x), static_cast<float>(start.y), 0, 0, 0, 1});
            mesh.shorelines.push_back({static_cast<float>(end.x), static_cast<float>(end.y), 0, 0, 0, 1});
            mesh.minimumElevation = std::min(mesh.minimumElevation, 0.0F);
            mesh.maximumElevation = std::max(mesh.maximumElevation, 0.0F);
        }
    }
}

ReliefMesh shorelineWithoutSurface(Bounds tile, const ReliefFrame& frame,
                                  std::span<const ReliefContourSegment> shorelines, std::stop_token stop) {
    ReliefMesh mesh{tile, tile.center(), {}, {}};
    appendShorelines(mesh, shorelines, stop);
    if (stop.stop_requested()) return {};
    // Even an empty mesh names its frame, so its provenance can be reported.
    mesh.frame = frame.datum.id;
    mesh.model = frame.model ? frame.model->identity() : "none";
    return mesh;
}

// Moves charted observations into the frame before any is inserted. An
// observation the model cannot relate to the frame is left out, never
// assumed to share it.
std::vector<ReliefControl> normalizeControls(const ReliefFrame& frame, std::span<const ReliefControl> controls,
                                             std::vector<ReliefProvenance>& provenance, std::stop_token stop) {
    const relief_profile::Scope timer(relief_profile::Stage::meshDatum);
    const auto first = provenance.size();
    for (const auto& source : frame.observations) {
        provenance.push_back({source.name, source.datum.id,
                              source.datum == frame.datum ? DatumStatus::identity : DatumStatus::transformed});
    }
    std::uint32_t orphans = 0;
    std::vector<ReliefControl> result;
    result.reserve(controls.size());
    for (const auto& control : controls) {
        if (stop.stop_requested()) return {};
        if (control.datum >= frame.observations.size()) {
            ++orphans;
            continue;
        }
        const auto& source = frame.observations[control.datum];
        auto& record = provenance[first + control.datum];
        if (source.datum == frame.datum) {
            ++record.used;
            result.push_back(control);
            continue;
        }
        // Each observation gets the separation at its own position.
        const auto separation = frame.model ? frame.model->separation(source.datum, frame.datum,
                                                                      control.position.x / metersPerDegree,
                                                                      mercatorLatitude(control.position.y))
                                            : std::nullopt;
        if (!separation || (separation->continued && control.kind != ReliefControlKind::landElevation)) {
            ++record.omitted;
            continue;
        }
        ++record.used;
        record.uncertainty = std::isnan(record.uncertainty) || std::isnan(separation->uncertainty)
            ? missing : std::max(record.uncertainty, static_cast<float>(separation->uncertainty));
        record.continued |= separation->continued;
        auto moved = control;
        moved.elevation = static_cast<float>(control.elevation + separation->meters);
        result.push_back(moved);
    }
    for (auto record = provenance.begin() + static_cast<std::ptrdiff_t>(first); record != provenance.end(); ++record) {
        if (record->status == DatumStatus::identity) continue;
        record->status = record->omitted == 0 ? DatumStatus::transformed :
                         record->used > 0 ? DatumStatus::partial : DatumStatus::unavailable;
    }
    if (orphans) provenance.push_back({"observations without a datum", "", DatumStatus::unavailable, 0, orphans});
    return result;
}

// Refine only the grid cells hit by charted observations. Subdividing both
// faces at a shared edge keeps the regular mesh connected.
class RefinedSurface {
public:
    RefinedSurface(ReliefMesh& mesh, const ElevationGrid& grid)
        : mesh_(mesh), grid_(grid), side_(grid.width - 3), half_(side_ * grid.step * 0.5),
          cells_(static_cast<std::size_t>(side_) * side_) {}

    ~RefinedSurface() {
        relief_profile::count(relief_profile::Counter::controlsInserted, controlsInserted_);
    }

    void partition(const ReliefCoast& coast, const std::vector<bool>& cut, std::stop_token stop) {
        for (int cell = 0; cell < side_ * side_; ++cell) {
            if (stop.stop_requested()) return;
            if (!cut[cell]) continue;
            relief_profile::count(relief_profile::Counter::partitionedCells);
            const auto faces = grid_.faces(cell % side_ + 1, cell / side_ + 1);
            std::vector<Face> pieces;
            for (const auto gridFace : faces) {
                const auto face = meshFace(grid_, gridFace);
                std::array<Point, 3> points;
                for (std::size_t i = 0; i < face.size(); ++i) {
                    const auto& vertex = mesh_.vertices[face[i]];
                    points[i] = {vertex.x, vertex.y};
                }
                if (const auto split = coast.split(points, cell % side_, cell / side_, side_, grid_.available(gridFace))) {
                    for (const auto& piece : *split) {
                        if (piece.material == ReliefMaterial::inferred && !grid_.available(gridFace)) continue;
                        Face indices;
                        for (std::size_t i = 0; i < indices.size(); ++i) {
                            indices[i] = coastVertex(piece.points[i], piece.material, coast);
                        }
                        if (!std::ranges::all_of(indices, [&](std::uint32_t index) { return drawable(index); })) {
                            continue;
                        }
                        if (indices[0] != indices[1] && indices[1] != indices[2] && indices[2] != indices[0]) {
                            pieces.push_back(indices);
                        }
                    }
                } else if (grid_.available(gridFace)) {
                    Face inferred;
                    for (std::size_t i = 0; i < inferred.size(); ++i) {
                        inferred[i] = coastVertex(points[i], ReliefMaterial::inferred, coast);
                    }
                    pieces.push_back(inferred);
                }
            }
            cells_[cell] = std::make_unique<std::vector<Face>>(std::move(pieces));
        }
    }

    // Clip exact unsupported datum regions out of water faces. A region may
    // be much narrower than a grid cell or contained entirely inside one.
    void withhold(const ReliefCoast& unavailable, const ReliefCoast& coast, std::stop_token stop) {
        if (!unavailable.hasLand()) return;
        const auto cut = unavailable.cutCells(side_);
        for (int cell = 0; cell < side_ * side_; ++cell) {
            if (stop.stop_requested()) return;
            const auto column = cell % side_;
            const auto row = cell / side_;
            const Point middle{(column + 0.5) * grid_.step - half_, half_ - (row + 0.5) * grid_.step};
            const bool split = !cut.empty() && cut[cell];
            if (!split && unavailable.materialAt(middle) != ReliefMaterial::land) continue;
            std::vector<Face> accepted;
            visitCell(cell, [&](const Face& face, std::size_t) {
                const auto kind = mesh_.vertices[face.front()].material;
                if (kind == ReliefMaterial::land) {
                    accepted.push_back(face);
                    return;
                }
                if (!split) return;
                std::array<Point, 3> points;
                for (std::size_t i = 0; i < face.size(); ++i) {
                    const auto& vertex = mesh_.vertices[face[i]];
                    points[i] = {vertex.x, vertex.y};
                }
                const auto pieces = unavailable.split(points, column, row, side_);
                if (!pieces) {
                    accepted.push_back(face);
                    return;
                }
                for (const auto& piece : *pieces) {
                    if (piece.material == ReliefMaterial::land) continue;
                    Face triangle;
                    for (std::size_t i = 0; i < triangle.size(); ++i) {
                        triangle[i] = coastVertex(piece.points[i], kind, coast);
                    }
                    if (triangle[0] != triangle[1] && triangle[1] != triangle[2] && triangle[0] != triangle[2] &&
                        std::ranges::all_of(triangle, [&](auto index) { return drawable(index); })) {
                        accepted.push_back(triangle);
                    }
                }
            });
            cells_[cell] = std::make_unique<std::vector<Face>>(std::move(accepted));
        }
    }

    // Whether add() put an observation into the mesh and, if not, whether it
    // fell in a hole left by seabed the frame cannot express.
    enum class Placement : std::uint8_t { placed, skipped, withheld };

    Placement add(const ReliefControl& control, bool nominalShoreline = false) {
        if (!std::isfinite(control.position.x) || !std::isfinite(control.position.y) ||
            !std::isfinite(control.elevation) || std::abs(control.elevation) > maxElevation) {
            return Placement::skipped;
        }
        constexpr std::size_t maxControls = 16'384;
        if (measurements_.size() >= maxControls) return Placement::skipped;

        auto position = local(control.position);
        const double margin = grid_.step * tolerance;
        if (std::abs(position.x) > half_ + margin || std::abs(position.y) > half_ + margin) return Placement::skipped;
        position.x = std::clamp(position.x, -half_, half_);
        position.y = std::clamp(position.y, -half_, half_);

        locate(position);
        auto& hits = hits_;
        if (hits.empty()) return withheldAt(position) ? Placement::withheld : Placement::skipped;
        if (!nominalShoreline) {
            // Drying heights remain water observations. Natural heights may
            // only constrain the charted land within their own footprint.
            std::erase_if(hits, [&](const Hit& hit) {
                const auto material = mesh_.vertices[hit.face.front()].material;
                return control.kind == ReliefControlKind::landElevation ? material != ReliefMaterial::land
                                                                        : material == ReliefMaterial::land;
            });
        }
        if (hits.empty()) return Placement::skipped;
        auto& existing = existing_;
        existing.clear();
        for (const auto& hit : hits) {
            for (const auto index : hit.face) {
                const auto& vertex = mesh_.vertices[index];
                if (std::abs(position.x - vertex.x) <= margin && std::abs(position.y - vertex.y) <= margin &&
                    std::ranges::find(existing, index) == existing.end()) {
                    existing.push_back(index);
                }
            }
        }
        if (!nominalShoreline) ++controlsInserted_;
        if (!existing.empty()) {
            for (const auto index : existing) apply(index, control, nominalShoreline);
            return Placement::placed;
        }

        // Bound dense, sub-pixel samples in one grid square while keeping
        // the surrounding squares and distant parts of the tile independent.
        constexpr std::size_t maxFacesPerCell = 256;
        if (std::ranges::any_of(hits, [&](const Hit& hit) {
                const auto& faces = cells_[hit.cell];
                return faces && faces->size() >= maxFacesPerCell;
            })) return Placement::skipped;

        const auto elevation = height(hits.front());
        const auto physical = physicalHeight(hits.front());
        std::array<std::optional<std::uint32_t>, 3> inserted;
        for (auto hit = hits.rbegin(); hit != hits.rend(); ++hit) {
            const auto material = mesh_.vertices[hit->face.front()].material;
            auto& index = inserted[static_cast<std::size_t>(material)];
            if (!index) {
                index = static_cast<std::uint32_t>(mesh_.vertices.size());
                mesh_.vertices.push_back({static_cast<float>(position.x), static_cast<float>(position.y),
                                          elevation, 0, 0, 1, material,
                                          grid_.interpolate(position, ReliefMaterial::inferred, true)});
                mesh_.physical.push_back(physical);
                apply(*index, control, nominalShoreline);
            }
            splitFace(*hit, *index);
        }
        return Placement::placed;
    }

    void triangulate(std::stop_token stop) {
        for (int cell = 0; cell < side_ * side_; ++cell) {
            if (stop.stop_requested()) return;
            visitCell(cell, [&](const Face& face, std::size_t) {
                mesh_.indices.insert(mesh_.indices.end(), face.begin(), face.end());
            });
        }
        if (!measurements_.empty() || !coastVertices_.empty()) updateNormals(stop);
        const auto margin = grid_.step * tolerance;
        for (const auto& [index, observation] : measurements_) {
            const auto& vertex = mesh_.vertices[index];
            if (std::abs(vertex.x) >= half_ - margin || std::abs(vertex.y) >= half_ - margin) {
                mesh_.boundaryPins.push_back({index, observation.shallowerLimit, observation.fixed,
                                              observation.nominalCoast});
            }
        }
    }

    void pinShorelines(std::span<const ReliefContourSegment> shorelines, const ReliefCoast& coast,
                       std::stop_token stop) {
        const double coastMargin = grid_.step * 0.5;
        for (const auto& segment : shorelines) {
            if (stop.stop_requested()) return;
            const auto line = clippedLine(segment, mesh_.origin, half_);
            if (!line) continue;
            const auto [start, end] = *line;
            const Point middle{(start.x + end.x) * 0.5, (start.y + end.y) * 0.5};
            const double halfLength = std::hypot(end.x - middle.x, end.y - middle.y);
            if (coast.shorelineDistance(middle, coastMargin) + halfLength < coastMargin) continue;

            const auto pin = [&](double fraction) {
                const Point point{std::lerp(start.x, end.x, fraction), std::lerp(start.y, end.y, fraction)};
                // The polygon surface already meets at zero near a shared
                // coast. A nearby parallel line would cut a second trench.
                if (coast.shorelineDistance(point, coastMargin) < coastMargin) return;
                add({{mesh_.origin.x + point.x, mesh_.origin.y + point.y}, 0, ReliefControlKind::depth}, true);
            };

            // Split the end faces first. Each remaining stretch cuts through
            // a face from edge to edge, so pinning those crossings creates a
            // continuous zero-height edge along the original shoreline.
            pin(0);
            pin(1);
            for (const auto fraction : edgeCrossings(start, end)) {
                if (stop.stop_requested()) return;
                pin(fraction);
            }
        }
    }

private:
    // The vertices' XY positions stay fixed as controls change elevation.
    // Cache the in-plane coefficients until topology changes.
    struct LocatedFace {
        Face indices;
        float x;
        float y;
        Point ab;
        Point ac;
        double area;
        double minimumNumerator;
    };

    static constexpr std::size_t maxCachedFaces = 384;
    static constexpr std::size_t maxDenseCachedFaces = 2560;

    struct LocationCache {
        int cell = -1;
        std::vector<LocatedFace> faces;
    };

    struct Hit {
        int cell;
        std::size_t index;
        Face face;
        std::array<double, 3> weights;
    };

    struct Measurement {
        bool fixed{};
        bool nominalCoast{};
        float shallowerLimit{-std::numeric_limits<float>::infinity()};
    };

    static constexpr double tolerance = 0.00005;

    std::uint32_t coastVertex(Point point, ReliefMaterial material, const ReliefCoast& coast) {
        const auto x = static_cast<float>(point.x), y = static_cast<float>(point.y);
        const auto gridPoint = gridPosition(point);
        const int col = std::clamp(static_cast<int>(std::lround(gridPoint.x)), 0, side_);
        const int row = std::clamp(static_cast<int>(std::lround(gridPoint.y)), 0, side_);
        const auto regularIndex = static_cast<std::uint32_t>(row * (side_ + 1) + col);
        const auto& regular = mesh_.vertices[regularIndex];
        if (regular.x == x && regular.y == y && regular.material == material) return regularIndex;
        const auto index = static_cast<std::uint32_t>(mesh_.vertices.size());
        const auto [entry, inserted] = coastVertices_.try_emplace(std::tuple{x, y, material}, index);
        if (!inserted) return entry->second;
        // Use one elevation at a shared position even when the two faces
        // use different colors. Land and water meet at charted zero.
        const auto heightAt = [&](Point p, ReliefMaterial kind) {
            const auto height = grid_.interpolate(p, kind);
            return kind == ReliefMaterial::inferred ? height : coastalHeight(height, coast, p, grid_.step, kind);
        };
        const auto kind = coast.materialAt(point);
        const auto elevation = heightAt(point, kind);
        const bool valid = std::isfinite(elevation);
        if (!valid) undrawable_.insert(index);
        mesh_.physical.push_back(grid_.interpolatePhysical(point, kind));
        ReliefVertex vertex{x, y, valid ? elevation : 0.0F, 0, 0, 1, material,
                            grid_.interpolate(point, ReliefMaterial::inferred, true)};
        if (std::abs(x) >= half_ - grid_.step * tolerance || std::abs(y) >= half_ - grid_.step * tolerance) {
            // Use the raster halo for normals shared with neighboring tiles.
            const auto at = [&](Point p) {
                const auto height = heightAt(p, coast.materialAt(p));
                return std::isfinite(height) ? height : vertex.elevation;
            };
            const auto dx = at({point.x - grid_.step, point.y}) - at({point.x + grid_.step, point.y});
            const auto dy = at({point.x, point.y - grid_.step}) - at({point.x, point.y + grid_.step});
            const auto length = std::hypot(dx, dy, 2 * grid_.step);
            vertex.nx = static_cast<float>(dx / length);
            vertex.ny = static_cast<float>(dy / length);
            vertex.nz = static_cast<float>(2 * grid_.step / length);
        }
        mesh_.vertices.push_back(vertex);
        if (valid) {
            mesh_.minimumElevation = std::min(mesh_.minimumElevation, elevation);
            mesh_.maximumElevation = std::max(mesh_.maximumElevation, elevation);
        }
        return index;
    }

    // Whether a vertex has a height to draw. Regular vertices take theirs
    // from the grid; coast vertices record a missing one when made.
    bool drawable(std::uint32_t index) const {
        const auto columns = static_cast<std::uint32_t>(side_ + 1);
        if (index < columns * columns) {
            return std::isfinite(grid_.elevation[grid_.index(static_cast<int>(index % columns) + 1,
                                                             static_cast<int>(index / columns) + 1)]);
        }
        return !undrawable_.contains(index);
    }

    // Whether a corner of the grid square holding a position is withheld seabed.
    bool withheldAt(Point position) const {
        if (grid_.withheld.empty()) return false;
        const auto [x, y] = gridPosition(position);
        const int col = static_cast<int>(std::floor(std::clamp(x, 0.0, side_ - 1.0)));
        const int row = static_cast<int>(std::floor(std::clamp(y, 0.0, side_ - 1.0)));
        for (const auto& [dx, dy] : {std::pair{0, 0}, std::pair{1, 0}, std::pair{0, 1}, std::pair{1, 1}}) {
            if (grid_.withheld[grid_.index(col + 1 + dx, row + 1 + dy)]) return true;
        }
        return false;
    }

    Point local(Point position) const {
        return {std::remainder(position.x - mesh_.origin.x, worldWidth), position.y - mesh_.origin.y};
    }

    Point gridPosition(Point point) const {
        return {(point.x + half_) / grid_.step, (half_ - point.y) / grid_.step};
    }

    template<class Visitor>
    void visitCellsAt(Point point, Visitor visit) const {
        const auto [x, y] = gridPosition(point);
        const auto cellAt = [&](double value) {
            return static_cast<int>(std::floor(std::clamp(value, 0.0, side_ - 1.0)));
        };
        for (int row = cellAt(y - tolerance); row <= cellAt(y + tolerance); ++row) {
            for (int col = cellAt(x - tolerance); col <= cellAt(x + tolerance); ++col) {
                visit(row * side_ + col);
            }
        }
    }

    std::vector<double> edgeCrossings(Point start, Point end) const {
        const double length = std::hypot(end.x - start.x, end.y - start.y);
        if (!(length > 0)) return {};
        const Point direction{(end.x - start.x) / length, (end.y - start.y) / length};
        const double margin = grid_.step * 1e-7;
        const double fractionMargin = margin / length;
        std::vector<double> gridBreaks{0, 1};
        const auto addGridBreaks = [&](double a, double b) {
            const auto [low, high] = std::minmax(a, b);
            for (int edge = static_cast<int>(std::floor(low)) + 1; edge < high; ++edge) {
                gridBreaks.push_back((edge - a) / (b - a));
            }
        };
        const auto first = gridPosition(start);
        const auto last = gridPosition(end);
        addGridBreaks(first.x, last.x);
        addGridBreaks(first.y, last.y);
        std::ranges::sort(gridBreaks);

        std::vector<double> crossings;
        const auto record = [&](Point displacement) {
            const double along = (direction.x * displacement.x + direction.y * displacement.y) / length;
            if (along > fractionMargin && along < 1.0 - fractionMargin) crossings.push_back(along);
        };
        const auto visitEdge = [&](std::uint32_t first, std::uint32_t last) {
            const auto& a = mesh_.vertices[first];
            const auto& b = mesh_.vertices[last];
            const Point da{a.x - start.x, a.y - start.y};
            const Point db{b.x - start.x, b.y - start.y};
            const double sideA = cross(direction, da);
            const double sideB = cross(direction, db);
            if (std::abs(sideA) <= margin) record(da);
            if (std::abs(sideB) <= margin) record(db);
            if ((sideA < -margin && sideB > margin) || (sideB < -margin && sideA > margin)) {
                const double fraction = sideA / (sideA - sideB);
                record({std::lerp(da.x, db.x, fraction), std::lerp(da.y, db.y, fraction)});
            }
        };
        for (std::size_t i = 1; i < gridBreaks.size(); ++i) {
            const auto middle = (gridBreaks[i - 1] + gridBreaks[i]) * 0.5;
            visitCellsAt({std::lerp(start.x, end.x, middle), std::lerp(start.y, end.y, middle)}, [&](int cell) {
                visitCell(cell, [&](Face face, std::size_t) {
                    for (std::size_t j = 0; j < face.size(); ++j) visitEdge(face[j], face[(j + 1) % face.size()]);
                });
            });
        }
        std::ranges::sort(crossings);
        const auto duplicates = std::ranges::unique(crossings, [fractionMargin](double a, double b) {
            return b - a <= fractionMargin;
        });
        crossings.erase(duplicates.begin(), duplicates.end());
        return crossings;
    }

    template<class Visitor>
    void visitCell(int cell, Visitor visit) const {
        if (const auto& faces = cells_[cell]) {
            for (std::size_t i = 0; i < faces->size(); ++i) visit((*faces)[i], i);
        } else {
            std::size_t index = 0;
            for (const auto face : grid_.faces(cell % side_ + 1, cell / side_ + 1)) {
                if (grid_.available(face)) visit(meshFace(grid_, face), index++);
            }
        }
    }

    std::vector<Face>& editCell(int cell) {
        auto& faces = cells_[cell];
        if (faces) return *faces;
        std::vector<Face> initial;
        initial.reserve(2);
        visitCell(cell, [&](Face face, std::size_t) { initial.push_back(face); });
        faces = std::make_unique<std::vector<Face>>(std::move(initial));
        return *faces;
    }

    LocationCache& locationCache(int cell) {
        // Include the row in the slot so that nearby cells at the same
        // column use different slots even on power-of-two grids.
        const auto row = cell / side_;
        return locations_[static_cast<std::size_t>(cell + 3 * row) % locations_.size()];
    }

    void splitFace(const Hit& hit, std::uint32_t index) {
        auto& faces = editCell(hit.cell);
        auto& location = denseLocation_.cell == hit.cell ? denseLocation_ : locationCache(hit.cell);
        const auto limit = &location == &denseLocation_ ? maxDenseCachedFaces : maxCachedFaces;
        const auto offset = static_cast<std::ptrdiff_t>(hit.index);
        faces.erase(faces.begin() + offset);
        if (location.cell == hit.cell) location.faces.erase(location.faces.begin() + offset);
        for (std::size_t edge = 0; edge < 3; ++edge) {
            if (!(hit.weights[edge] > tolerance)) continue;
            const Face triangle{hit.face[(edge + 1) % 3], hit.face[(edge + 2) % 3], index};
            faces.push_back(triangle);
            if (location.cell != hit.cell) continue;
            if (location.faces.size() >= limit) location.cell = -1;
            else location.faces.push_back(locatedFace(triangle));
        }
    }

    LocatedFace locatedFace(const Face& face) const {
        const auto& a = mesh_.vertices[face[0]];
        const auto& b = mesh_.vertices[face[1]];
        const auto& c = mesh_.vertices[face[2]];
        const Point ab{static_cast<double>(b.x) - a.x, static_cast<double>(b.y) - a.y};
        const Point ac{static_cast<double>(c.x) - a.x, static_cast<double>(c.y) - a.y};
        const double area = cross(ab, ac);
        // Only reject clear misses before dividing. Keep the original
        // barycentric tests for points near an edge.
        constexpr double relaxedTolerance = tolerance * (1 + 4 * std::numeric_limits<double>::epsilon());
        return {face, a.x, a.y, ab, ac, area, -area * relaxedTolerance};
    }

    std::optional<std::array<double, 3>> weights(const LocatedFace& face, Point point, double minimumArea) const {
        if (!(face.area > minimumArea)) return std::nullopt;
        const Point ap{point.x - face.x, point.y - face.y};
        const double numeratorB = cross(ap, face.ac);
        if (numeratorB < face.minimumNumerator) return std::nullopt;
        const double numeratorC = cross(face.ab, ap);
        if (numeratorC < face.minimumNumerator) return std::nullopt;

        const double wb = numeratorB / face.area;
        const double wc = numeratorC / face.area;
        const double wa = 1.0 - wb - wc;
        if (wa < -tolerance || wb < -tolerance || wc < -tolerance) return std::nullopt;
        return std::array{wa, wb, wc};
    }

    void locate(Point point) {
        hits_.clear();
        const double minimumArea = grid_.step * grid_.step * 1e-12;
        visitCellsAt(point, [&](int cell) {
            const auto addHit = [&](const LocatedFace& face, std::size_t index) {
                if (auto hit = weights(face, point, minimumArea)) hits_.push_back({cell, index, face.indices, *hit});
            };
            if (const auto& faces = cells_[cell]; faces && faces->size() <= maxDenseCachedFaces) {
                auto& regular = locationCache(cell);
                auto& location = denseLocation_.cell == cell || faces->size() > maxCachedFaces ? denseLocation_ : regular;
                if (location.cell != cell) {
                    location.faces.clear();
                    location.faces.reserve(&location == &denseLocation_ ? maxDenseCachedFaces : maxCachedFaces);
                    for (const auto& face : *faces) location.faces.push_back(locatedFace(face));
                    location.cell = cell;
                }
                for (std::size_t i = 0; i < location.faces.size(); ++i) addHit(location.faces[i], i);
            } else {
                visitCell(cell, [&](Face face, std::size_t index) { addHit(locatedFace(face), index); });
            }
        });
    }

    float height(const Hit& hit) const {
        double elevation = 0;
        for (std::size_t i = 0; i < 3; ++i) elevation += hit.weights[i] * mesh_.vertices[hit.face[i]].elevation;
        return static_cast<float>(elevation);
    }

    // NaN unless every corner of the face has a physical elevation.
    float physicalHeight(const Hit& hit) const {
        double elevation = 0;
        for (std::size_t i = 0; i < 3; ++i) elevation += hit.weights[i] * mesh_.physical[hit.face[i]];
        return static_cast<float>(elevation);
    }

    void apply(std::uint32_t index, const ReliefControl& control, bool nominalShoreline) {
        auto& observation = measurements_[index];
        auto& elevation = mesh_.vertices[index].elevation;
        auto& physical = mesh_.physical[index];
        if (nominalShoreline) {
            // An encoded survey observation can coincide with a charted
            // shoreline. The nominal shoreline should not move it, and it
            // never changes the physical elevation.
            if (!observation.fixed && !std::isfinite(observation.shallowerLimit)) elevation = 0;
            observation.nominalCoast = true;
        } else if (control.kind == ReliefControlKind::depthLimit) {
            // A least depth: the surface may be no deeper than the limit.
            observation.shallowerLimit = std::max(observation.shallowerLimit, control.elevation);
            elevation = std::max(elevation, observation.shallowerLimit);
            physical = std::isfinite(physical) ? std::max(physical, observation.shallowerLimit)
                                               : observation.shallowerLimit;
        } else if (!observation.fixed) {
            // The loader submits the finest chart first. Coarser coincident
            // observations cannot move a pinned sounding or contour.
            observation.fixed = true;
            elevation = std::max(control.elevation, observation.shallowerLimit);
            physical = elevation;
        }
        if (!nominalShoreline && mesh_.vertices[index].material == ReliefMaterial::inferred) {
            mesh_.vertices[index].classificationElevation = -std::abs(control.elevation);
        }
        mesh_.minimumElevation = std::min(mesh_.minimumElevation, elevation);
        mesh_.maximumElevation = std::max(mesh_.maximumElevation, elevation);
    }

    void updateNormals(std::stop_token stop) {
        std::vector<Normal> summed(mesh_.vertices.size());
        for (std::size_t i = 0; i < mesh_.indices.size(); i += 3) {
            if (stop.stop_requested()) return;
            const auto a = mesh_.indices[i], b = mesh_.indices[i + 1], c = mesh_.indices[i + 2];
            const auto& origin = mesh_.vertices[a];
            const auto edge = [&](std::uint32_t index) -> Normal {
                const auto& vertex = mesh_.vertices[index];
                return {static_cast<double>(vertex.x) - origin.x, static_cast<double>(vertex.y) - origin.y,
                        static_cast<double>(vertex.elevation) - origin.elevation};
            };
            const auto [bx, by, bz] = edge(b);
            const auto [cx, cy, cz] = edge(c);
            const Normal normal{by * cz - bz * cy, bz * cx - bx * cz, bx * cy - by * cx};
            for (const auto index : {a, b, c}) {
                for (std::size_t axis = 0; axis < normal.size(); ++axis) summed[index][axis] += normal[axis];
            }
        }
        for (std::size_t i = 0; i < summed.size(); ++i) {
            auto& vertex = mesh_.vertices[i];
            // Regular boundary vertices retain the sampled halo normals so
            // neighboring tiles shade the same underlying edge.
            const double margin = grid_.step * tolerance;
            if (std::abs(vertex.x) >= half_ - margin || std::abs(vertex.y) >= half_ - margin) continue;
            const auto [nx, ny, nz] = summed[i];
            if (const double length = std::hypot(nx, ny, nz); length > 0) {
                vertex.nx = static_cast<float>(nx / length);
                vertex.ny = static_cast<float>(ny / length);
                vertex.nz = static_cast<float>(nz / length);
            }
        }
    }

    ReliefMesh& mesh_;
    const ElevationGrid& grid_;
    int side_;
    double half_;
    std::vector<std::unique_ptr<std::vector<Face>>> cells_;
    // Dense source polygons may have many faces. Bound this acceleration
    // cache per tile and keep the ordinary scan for unusually large cells.
    std::array<LocationCache, 8> locations_;
    LocationCache denseLocation_;
    std::vector<Hit> hits_;
    std::vector<std::uint32_t> existing_;
    std::uint64_t controlsInserted_{};
    std::map<std::uint32_t, Measurement> measurements_;
    std::map<std::tuple<float, float, ReliefMaterial>, std::uint32_t> coastVertices_;
    std::set<std::uint32_t> undrawable_;
};

} // namespace

double OffshoreElevationGrid::elevationAt(Point local, Bounds bounds) const {
    if (width < 4 || width > maxGridIntervals + 3 || elevations.size() != width * width ||
        !bounds.valid() || bounds.west >= bounds.east || bounds.south >= bounds.north ||
        !std::isfinite(local.x) || !std::isfinite(local.y)) return missing;
    const int intervals = static_cast<int>(width) - 3;
    const auto locate = [intervals](double value, double extent) {
        const double step = extent / intervals;
        // The rendered dense mesh stores local X and Y coordinates as floats.
        const auto knot = [&](int i) { return static_cast<float>(i * step - extent * 0.5); };
        const double position = std::clamp((value + extent * 0.5) / step, 0.0, static_cast<double>(intervals - 1));
        int first = static_cast<int>(position);
        if (first > 0 && value < knot(first)) --first;
        else if (first + 1 < intervals && value > knot(first + 1)) ++first;
        const double left = knot(first), right = knot(first + 1);
        return std::pair{first, std::clamp((value - left) / (right - left), 0.0, 1.0)};
    };
    const auto [col, x] = locate(local.x, bounds.east - bounds.west);
    const auto [row, y] = locate(-local.y, bounds.north - bounds.south);
    const auto nw = static_cast<std::size_t>(row + 1) * width + col + 1;
    const double ne = elevations[nw + 1], sw = elevations[nw + width];
    if (x + y <= 1.0) return (1.0 - x - y) * elevations[nw] + x * ne + y * sw;
    return (x + y - 1.0) * elevations[nw + width + 1] + (1.0 - x) * sw + (1.0 - y) * ne;
}

double ReliefMesh::physicalOnTriangle(std::array<std::uint32_t, 3> face, std::array<double, 3> weights) const {
    if (!offshoreGrid.width || offshoreGrid.visualOnly) {
        // Stitching can resolve the physical vertices of a perimeter triangle
        // even when the offshore grid itself contains only display elevations.
        return weights[0] * physical[face[0]] + weights[1] * physical[face[1]] + weights[2] * physical[face[2]];
    }
    Point local{};
    double adjustment = 0;
    for (std::size_t i = 0; i < face.size(); ++i) {
        const auto& vertex = vertices[face[i]];
        local.x += weights[i] * vertex.x;
        local.y += weights[i] * vertex.y;
        if (offshoreGrid.stitched) {
            // Honor an elected shared-edge height while retaining the original interior relief.
            adjustment += weights[i] * (physical[face[i]] - offshoreGrid.elevationAt({vertex.x, vertex.y}, bounds));
        }
    }
    return offshoreGrid.elevationAt(local, bounds) + adjustment;
}

bool offshoreRasterInputs(std::span<const ReliefRaster> rasters, const VerticalDatum& datum) {
    return !rasters.empty() && datum.known() && std::ranges::all_of(rasters, [&](const ReliefRaster& source) {
        return source.kind == ReliefRasterKind::regional && !source.landOnly &&
               source.footprint.empty() && source.datum == datum;
    });
}

ReliefMesh prepareReliefMesh(Bounds tile, const ReliefFrame& frame, std::span<const ReliefRaster> rasters,
                             int gridIntervals, std::stop_token stop, std::span<const ReliefControl> controls,
                             std::span<const ReliefContourSegment> shorelines,
                             std::span<const ReliefSurfaceMask> surfaceMasks,
                             std::span<const ReliefSurfaceMask> datumMasks, bool allowOffshoreDecimation) {
    const double width = tile.east - tile.west;
    const double height = tile.north - tile.south;
    if (!tile.valid() || width <= 0 || width > worldWidth || std::abs(width - height) > width * 1e-9 ||
        gridIntervals < 1 || gridIntervals > maxGridIntervals) {
        throw std::invalid_argument("Invalid Web Mercator relief tile or grid spacing");
    }
    if (stop.stop_requested()) return {};
    using relief_profile::Stage;
    std::optional<relief_profile::Scope> timer(std::in_place, Stage::meshCoast);
    const ReliefCoast coast(tile, surfaceMasks, stop);
    if (rasters.empty() && coast.empty()) return shorelineWithoutSurface(tile, frame, shorelines, stop);
    const auto cut = coast.uniformMaterial() == ReliefMaterial::inferred ? coast.cutCells(gridIntervals) :
                     std::vector<bool>{};
    timer.emplace(Stage::meshSample);
    std::vector<ReliefProvenance> provenance;
    auto grid = sample(tile, frame, rasters, gridIntervals, stop, coast, cut, provenance);
    if (stop.stop_requested()) return {};
    timer.emplace(Stage::meshFinish);
    const auto normal = normals(grid, stop);
    if (stop.stop_requested()) return {};

    ReliefMesh mesh{tile, tile.center(), {}, {}};
    mesh.frame = frame.datum.id;
    mesh.model = frame.model ? frame.model->identity() : "none";
    mesh.minimumElevation = std::numeric_limits<float>::infinity();
    mesh.maximumElevation = -std::numeric_limits<float>::infinity();
    const auto addVertex = [&](int x, int y) {
        const auto index = grid.index(x, y);
        auto [nx, ny, nz] = normal[index];
        if (const auto length = std::hypot(nx, ny, nz); length > 0.0) {
            nx /= length;
            ny /= length;
            nz /= length;
        } else {
            nz = 1.0;
        }
        const auto elevation = grid.elevation[index];
        const bool valid = std::isfinite(elevation);
        if (valid) {
            mesh.minimumElevation = std::min(mesh.minimumElevation, elevation);
            mesh.maximumElevation = std::max(mesh.maximumElevation, elevation);
        }
        const auto result = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertices.push_back({static_cast<float>((x - 1) * grid.step - width * 0.5),
            static_cast<float>(height * 0.5 - (y - 1) * grid.step), valid ? elevation : 0,
            static_cast<float>(nx), static_cast<float>(ny), static_cast<float>(nz),
            grid.material[index], grid.classification[index]});
        mesh.physical.push_back(grid.physical[index]);
        return result;
    };

    // Native regional rasters in the same frame supply all three fields
    // identically (drawn, classified and physical). The error check sees the
    // fused grid, including any change across overlapping rasters. Require
    // continuous deep water across the entire tile and its halo.
    const bool visualOffshore = !rasters.empty() && std::ranges::all_of(rasters, [](const ReliefRaster& source) {
        return source.nativePreview != ReliefNativePreview::none;
    }) && std::ranges::none_of(grid.physical, [](float z) { return std::isfinite(z); });
    if (allowOffshoreDecimation && controls.empty() && shorelines.empty() && surfaceMasks.empty() &&
        datumMasks.empty() && (visualOffshore || offshoreRasterInputs(rasters, frame.datum)) &&
        std::ranges::all_of(grid.elevation, [](float z) { return std::isfinite(z) && z < -200.0F; })) {
        if (triangulateOffshore(mesh, grid, addVertex, stop)) {
            // Keep conservative culling bounds even for extrema between kept knots.
            for (int y = 1; y <= gridIntervals + 1; ++y) {
                const auto begin = grid.elevation.begin() + grid.index(1, y);
                const auto [lo, hi] = std::minmax_element(begin, begin + gridIntervals + 1);
                mesh.minimumElevation = std::min(mesh.minimumElevation, *lo);
                mesh.maximumElevation = std::max(mesh.maximumElevation, *hi);
            }
            mesh.offshoreGrid = {static_cast<std::uint32_t>(grid.width),
                                 visualOffshore ? std::move(grid.elevation) : std::move(grid.physical),
                                 false, visualOffshore};
            mesh.provenance = std::move(provenance);
            return mesh;
        }
        if (stop.stop_requested()) return {};
    }
    mesh.vertices.reserve(static_cast<std::size_t>(gridIntervals + 1) * (gridIntervals + 1));
    mesh.physical.reserve(mesh.vertices.capacity());
    mesh.indices.reserve(static_cast<std::size_t>(gridIntervals) * gridIntervals * 6);
    for (int y = 1; y <= gridIntervals + 1; ++y) {
        if (stop.stop_requested()) return {};
        for (int x = 1; x <= gridIntervals + 1; ++x) addVertex(x, y);
    }
    timer.emplace(Stage::meshDatum);
    const auto observationRecords = provenance.size();
    const auto normalized = normalizeControls(frame, controls, provenance, stop);
    if (stop.stop_requested()) return {};
    RefinedSurface surface(mesh, grid);
    timer.emplace(Stage::meshPartition);
    if (!cut.empty()) surface.partition(coast, cut, stop);
    const ReliefCoast unavailable(tile, datumMasks, stop, false);
    surface.withhold(unavailable, coast, stop);
    timer.emplace(Stage::meshControls);
    const bool hasUnavailable = unavailable.hasLand();
    for (const auto& control : normalized) {
        if (stop.stop_requested()) return {};
        const auto placement = surface.add(control);
        if (placement == RefinedSurface::Placement::placed) continue;
        if (placement == RefinedSurface::Placement::skipped) {
            // Count a skipped observation if an unresolved datum left a
            // hole in the seabed at its position.
            if (!hasUnavailable) continue;
            const Point position{std::remainder(control.position.x - mesh.origin.x, worldWidth),
                                 control.position.y - mesh.origin.y};
            if (unavailable.materialAt(position) != ReliefMaterial::land) continue;
        }
        auto& record = provenance[observationRecords + control.datum];
        --record.used;
        ++record.omitted;
        record.status = record.used > 0 ? DatumStatus::partial : DatumStatus::unavailable;
    }
    timer.emplace(Stage::meshShorelines);
    surface.pinShorelines(shorelines, coast, stop);
    timer.emplace(Stage::meshFinish);
    surface.triangulate(stop);
    if (stop.stop_requested()) return {};
    if (mesh.indices.empty()) {
        auto coastOnly = shorelineWithoutSurface(tile, frame, shorelines, stop);
        coastOnly.provenance = std::move(provenance);
        return coastOnly;
    }
    appendShorelines(mesh, shorelines, stop);
    if (stop.stop_requested()) return {};
    mesh.provenance = std::move(provenance);
    return mesh;
}

namespace {

constexpr std::array<char, 8> reliefMeshMagic{'R', 'E', 'L', 'M', 'E', 'S', 'H', '5'};
constexpr std::uint64_t maxReliefMeshBytes = 256ULL << 20;
constexpr std::uint32_t maxProvenance = 4096;
constexpr std::uint32_t maxText = 4096;

struct ReliefMeshHeader {
    Bounds bounds;
    Point origin;
    std::uint64_t vertexCount;
    std::uint64_t indexCount;
    std::uint64_t shorelineCount;
    float minimumElevation;
    float maximumElevation;
};
static_assert(sizeof(ReliefMeshHeader) == 80);
static_assert(std::is_trivially_copyable_v<ReliefVertex> && sizeof(ReliefVertex) == 32);

class MeshReader {
public:
    explicit MeshReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}

    bool read(void* target, std::size_t size) {
        if (size > bytes_.size()) return false;
        if (size) std::memcpy(target, bytes_.data(), size);
        bytes_ = bytes_.subspan(size);
        return true;
    }

    template<class T>
    bool values(std::vector<T>& output, std::uint64_t count) {
        if (count > bytes_.size() / sizeof(T)) return false;
        output.resize(count);
        return read(output.data(), count * sizeof(T));
    }

    bool text(std::string& output) {
        std::uint32_t size{};
        if (!read(&size, sizeof(size)) || size > maxText || size > bytes_.size()) return false;
        output.assign(reinterpret_cast<const char*>(bytes_.data()), size);
        bytes_ = bytes_.subspan(size);
        return true;
    }

    [[nodiscard]] bool done() const { return bytes_.empty(); }

private:
    std::span<const std::uint8_t> bytes_;
};

std::optional<ReliefMesh> parseReliefMesh(std::span<const std::uint8_t> payload) {
    ReliefMeshHeader header{};
    MeshReader input(payload);
    if (!input.read(&header, sizeof(header)) || header.vertexCount > maxReliefMeshBytes ||
        header.indexCount > maxReliefMeshBytes || header.shorelineCount > maxReliefMeshBytes) {
        return std::nullopt;
    }
    ReliefMesh mesh;
    mesh.bounds = header.bounds;
    mesh.origin = header.origin;
    mesh.minimumElevation = header.minimumElevation;
    mesh.maximumElevation = header.maximumElevation;
    std::uint32_t records{};
    if (!input.values(mesh.vertices, header.vertexCount) || !input.values(mesh.indices, header.indexCount) ||
        !input.values(mesh.shorelines, header.shorelineCount) || !input.values(mesh.physical, header.vertexCount) ||
        !input.text(mesh.frame) || !input.text(mesh.model) || !input.read(&records, sizeof(records)) ||
        records > maxProvenance) {
        return std::nullopt;
    }
    mesh.provenance.resize(records);
    for (auto& record : mesh.provenance) {
        std::uint8_t status{}, continued{};
        if (!input.text(record.source) || !input.text(record.datum) || !input.read(&status, 1) ||
            status > static_cast<std::uint8_t>(DatumStatus::unavailable) || !input.read(&record.used, 4) ||
            !input.read(&record.omitted, 4) || !input.read(&record.uncertainty, 4) || !input.read(&continued, 1)) {
            return std::nullopt;
        }
        record.status = static_cast<DatumStatus>(status);
        record.continued = continued != 0;
    }
    std::uint32_t pins{};
    if (!input.read(&pins, sizeof(pins)) || pins > mesh.vertices.size()) return std::nullopt;
    mesh.boundaryPins.resize(pins);
    for (std::size_t i = 0; i < pins; ++i) {
        auto& pin = mesh.boundaryPins[i];
        std::uint8_t flags{};
        if (!input.read(&pin.index, sizeof(pin.index)) || !input.read(&pin.shallowerLimit, sizeof(pin.shallowerLimit)) ||
            !input.read(&flags, sizeof(flags)) || flags > 3 || pin.index >= mesh.vertices.size() ||
            (i > 0 && pin.index <= mesh.boundaryPins[i - 1].index) || std::isnan(pin.shallowerLimit)) {
            return std::nullopt;
        }
        pin.fixed = (flags & 1) != 0;
        pin.nominalCoast = (flags & 2) != 0;
    }
    std::uint32_t edgeModels{};
    if (!input.read(&edgeModels, sizeof(edgeModels)) || edgeModels > maxProvenance) return std::nullopt;
    mesh.sharedEdgeModels.resize(edgeModels);
    for (auto& model : mesh.sharedEdgeModels) {
        if (!input.text(model) || model.empty()) return std::nullopt;
    }
    if (!input.done()) {
        auto& grid = mesh.offshoreGrid;
        std::uint8_t flags{};
        if (!input.read(&grid.width, sizeof(grid.width)) || grid.width < 4 || grid.width > maxGridIntervals + 3 ||
            !input.values(grid.elevations, grid.width * grid.width) || !input.read(&flags, sizeof(flags)) ||
            flags > 3) {
            return std::nullopt;
        }
        std::uint32_t bits{};
        for (auto& z : grid.elevations) {
            bits += std::bit_cast<std::uint32_t>(z);
            z = std::bit_cast<float>(bits);
            if (!std::isfinite(z)) return std::nullopt;
        }
        grid.stitched = (flags & 1) != 0;
        grid.visualOnly = (flags & 2) != 0;
    }
    if (!input.done() || mesh.frame.empty() || mesh.indices.size() % 3 != 0 ||
        std::ranges::any_of(mesh.indices, [&](std::uint32_t index) { return index >= mesh.vertices.size(); })) {
        return std::nullopt;
    }
    return mesh;
}

} // namespace

std::optional<ReliefMesh> readReliefMesh(const fs::path& path, bool markUsed) {
    std::vector<std::uint8_t> bytes;
    try {
        bytes = readWholeFile(path, maxReliefMeshBytes);
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
    constexpr auto trailer = sizeof(std::uint64_t);
    if (bytes.size() < reliefMeshMagic.size() + sizeof(std::uint64_t) + trailer ||
        !std::equal(reliefMeshMagic.begin(), reliefMeshMagic.end(), bytes.data())) {
        return std::nullopt;
    }
    const auto checked = std::span(bytes).first(bytes.size() - trailer);
    Xxh64 checksum;
    checksum.add(checked.data(), checked.size());
    std::uint64_t expected{};
    std::memcpy(&expected, bytes.data() + checked.size(), sizeof(expected));
    if (expected != checksum.value()) return std::nullopt;
    const auto body = checked.subspan(reliefMeshMagic.size());
    std::uint64_t size{};
    std::memcpy(&size, body.data(), sizeof(size));
    if (size > maxReliefMeshBytes) return std::nullopt;
    std::optional<ReliefMesh> mesh;
    try {
        mesh = parseReliefMesh(zstdDecompress(body.subspan(sizeof(size)), static_cast<std::size_t>(size)));
    } catch (const std::runtime_error&) {
        return std::nullopt;
    }
    if (mesh && markUsed) markCacheEntryUsed(path);
    return mesh;
}

void writeReliefMesh(const fs::path& path, const ReliefMesh& mesh) {
    fs::create_directories(path.parent_path());
    std::vector<std::uint8_t> payload;
    const auto append = [&](const void* data, std::size_t size) {
        if (size == 0) return;
        const auto* bytes = static_cast<const std::uint8_t*>(data);
        payload.insert(payload.end(), bytes, bytes + size);
    };
    if (mesh.physical.size() != mesh.vertices.size() || mesh.frame.empty() || mesh.frame.size() > maxText ||
        mesh.model.size() > maxText || mesh.provenance.size() > maxProvenance ||
        mesh.sharedEdgeModels.size() > maxProvenance) {
        throw std::invalid_argument("A relief mesh needs a datum frame and a physical elevation per vertex");
    }
    const ReliefMeshHeader header{mesh.bounds, mesh.origin, mesh.vertices.size(), mesh.indices.size(),
                                  mesh.shorelines.size(), mesh.minimumElevation, mesh.maximumElevation};
    const auto text = [&](const std::string& value) {
        const auto size = static_cast<std::uint32_t>(std::min<std::size_t>(value.size(), maxText));
        append(&size, sizeof(size));
        append(value.data(), size);
    };
    append(&header, sizeof(header));
    append(mesh.vertices.data(), mesh.vertices.size() * sizeof(ReliefVertex));
    append(mesh.indices.data(), mesh.indices.size() * sizeof(std::uint32_t));
    append(mesh.shorelines.data(), mesh.shorelines.size() * sizeof(ReliefVertex));
    append(mesh.physical.data(), mesh.physical.size() * sizeof(float));
    text(mesh.frame);
    text(mesh.model);
    const auto records = static_cast<std::uint32_t>(mesh.provenance.size());
    append(&records, sizeof(records));
    for (const auto& record : mesh.provenance) {
        text(record.source);
        text(record.datum);
        const auto status = static_cast<std::uint8_t>(record.status);
        const std::uint8_t continued = record.continued;
        append(&status, 1);
        append(&record.used, 4);
        append(&record.omitted, 4);
        append(&record.uncertainty, 4);
        append(&continued, 1);
    }
    const auto pins = static_cast<std::uint32_t>(mesh.boundaryPins.size());
    append(&pins, sizeof(pins));
    for (const auto& pin : mesh.boundaryPins) {
        append(&pin.index, sizeof(pin.index));
        append(&pin.shallowerLimit, sizeof(pin.shallowerLimit));
        const auto flags = static_cast<std::uint8_t>((pin.fixed ? 1 : 0) | (pin.nominalCoast ? 2 : 0));
        append(&flags, sizeof(flags));
    }
    const auto models = static_cast<std::uint32_t>(mesh.sharedEdgeModels.size());
    append(&models, sizeof(models));
    for (const auto& model : mesh.sharedEdgeModels) text(model);
    const auto& grid = mesh.offshoreGrid;
    if (grid.width || !grid.elevations.empty()) {
        if (grid.width < 4 || grid.width > maxGridIntervals + 3 || grid.elevations.size() != grid.width * grid.width) {
            throw std::invalid_argument("Invalid offshore elevation grid dimensions");
        }
        append(&grid.width, sizeof(grid.width));
        // Smooth bathymetry repeats small differences in adjacent float bit
        // patterns. Unsigned differencing is reversible through zero and wrap.
        const auto first = payload.size();
        payload.resize(first + grid.elevations.size() * sizeof(float));
        auto* next = payload.data() + first;
        std::uint32_t previous{};
        for (const float z : grid.elevations) {
            const auto bits = std::bit_cast<std::uint32_t>(z);
            const auto delta = bits - previous;
            std::memcpy(next, &delta, sizeof(delta));
            next += sizeof(delta);
            previous = bits;
        }
        const std::uint8_t flags = (grid.stitched ? 1 : 0) | (grid.visualOnly ? 2 : 0);
        append(&flags, sizeof(flags));
    }
    const std::uint64_t size = payload.size();
    const auto frame = zstdCompress(payload);
    Xxh64 checksum;
    checksum.add(reliefMeshMagic.data(), reliefMeshMagic.size());
    checksum.add(&size, sizeof(size));
    checksum.add(frame.data(), frame.size());
    const auto value = checksum.value();
    const auto bytes = [](const auto& value) {
        return std::span(reinterpret_cast<const std::uint8_t*>(&value), sizeof(value));
    };
    publishFile(path, {bytes(reliefMeshMagic), bytes(size), frame, bytes(value)});
}

} // namespace chart
