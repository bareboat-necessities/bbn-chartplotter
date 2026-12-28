/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "terrain/regional_terrain.hpp"
#include "terrain/terrain_trace.hpp"

#include "core/coordinates.hpp"
#include "relief/raster_sidecars.hpp"
#include "relief/relief_loader.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"

#include <gdal_priv.h>
#include <ogr_spatialref.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <exception>
#include <future>
#include <iostream>
#include <map>
#include <list>
#include <mutex>
#include <numbers>
#include <set>
#include <shared_mutex>
#include <string_view>
#include <sys/stat.h>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Dataset = std::unique_ptr<GDALDataset, decltype(&GDALClose)>;
using Transform = std::unique_ptr<OGRCoordinateTransformation, decltype(&OGRCoordinateTransformation::DestroyCT)>;

constexpr int maxRasterDimension = 2048;
constexpr std::size_t maxCandidates = HeightTile::maximumContributors - 1;
constexpr std::string_view normalizationVersion = "regional-heightfield-v7";
constexpr std::string_view gebcoDoi = "10.5285/4f68d5c7-45eb-f999-e063-7086abc036fa";
constexpr std::string_view visualDatum = "Approximate visual sea level";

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
        // ERDDAP's coordinate metadata describes sample centers.
        const auto stepX = ((*longitude)[1] - (*longitude)[0]) / (width - 1);
        const auto stepY = ((*latitude)[1] - (*latitude)[0]) / (height - 1);
        transform = {(*longitude)[0] - stepX * 0.5, stepX, 0.0, (*latitude)[1] + stepY * 0.5, 0.0, -stepY};
    }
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
    return dataset.GetRasterXSize() > 1 && dataset.GetRasterYSize() > 1 && xStep > 0.0 && yStep < 0.0 &&
        xRotation == 0.0 && yRotation == 0.0 &&
        west >= -180.0 - epsilon && east <= 180.0 + epsilon && south >= -90.0 - epsilon && north <= 90.0 + epsilon;
}

std::string rawIdentity(const ReliefRaster& source, std::stop_token stop = {}) {
    return relief_detail::rasterIdentity(source.path, stop);
}

bool eligible(const RegionalReliefRaster& source) noexcept {
    return regionalTerrainProvider(source.raster()) == source.provider;
}

bool sameRaster(const RegionalReliefRaster& a, const RegionalReliefRaster& b) {
    return a.provider == b.provider && a.raster().path == b.raster().path &&
           a.raster().identity == b.raster().identity && a.raster().datum == b.raster().datum &&
           a.raster().source == b.raster().source;
}

bool samePath(const RegionalReliefRaster& a, const RegionalReliefRaster& b) {
    return a.raster().path == b.raster().path;
}

bool rasterOrder(const RegionalReliefRaster& a, const RegionalReliefRaster& b) {
    return a.raster().path < b.raster().path;
}

// The first eligible sources that `current` accepts, in path order.
// Empty once `stop` is requested, since identities may then be incomplete.
template<class Current>
std::vector<RegionalReliefRaster> selectCandidates(const RegionalReliefInputs& inputs, std::stop_token stop,
                                                   const Current& current) {
    std::vector<RegionalReliefRaster> candidates;
    for (const auto& source : inputs.rasters) {
        if (stop.stop_requested()) return {};
        if (candidates.size() == maxCandidates) break;
        if (!eligible(source)) continue;
        const bool accepted = current(source);
        if (stop.stop_requested()) return {};
        if (accepted) candidates.push_back(source);
    }
    std::ranges::sort(candidates, rasterOrder);
    candidates.erase(std::unique(candidates.begin(), candidates.end(), samePath), candidates.end());
    return candidates;
}

std::vector<RegionalReliefRaster> validatedCandidates(const RegionalReliefInputs& inputs, bool* replaced,
                                                      std::stop_token stop) {
    if (replaced) *replaced = false;
    return selectCandidates(inputs, stop, [&](const RegionalReliefRaster& source) {
        const auto identity = rawIdentity(source.raster(), stop);
        if (identity == source.raster().identity) return true;
        if (replaced && !identity.empty() && !stop.stop_requested()) *replaced = true;
        return false;
    });
}

TerrainTileId sourceDomain(const ReliefRaster& raster, ReliefTile fallback) {
    const auto index = [](const fs::path& component) -> int {
        const auto& value = component.generic_string();
        int number = -1;
        const auto last = value.data() + value.size();
        const auto result = std::from_chars(value.data(), last, number);
        return result.ec == std::errc{} && result.ptr == last ? number : -1;
    };
    const auto column = raster.path.parent_path();
    const auto level = column.parent_path();
    const auto provider = level.parent_path();
    if (provider.parent_path().filename() == "relief-v1") {
        const TerrainTileId cached{index(level.filename()), index(column.filename()), index(raster.path.stem())};
        if (validTerrainTileId(cached)) return cached;
    }
    return {fallback.zoom, fallback.x, fallback.y};
}

Bounds paddedDomain(TerrainTileId id, double padding) {
    const auto box = terrainTileBounds(id);
    const auto margin = (box.east - box.west) * padding;
    return {box.west - margin, box.south - margin, box.east + margin, box.north + margin};
}

std::pair<int, int> indexRange(double minimum, double maximum, int count) {
    const auto integer = [count](double fraction) {
        return static_cast<int>(std::floor(std::clamp(fraction, 0.0, 1.0) * count));
    };
    return {std::max(0, integer(minimum)), std::min(count - 1, integer(maximum))};
}

void addText(Xxh64& hash, std::string_view text) {
    const auto count = static_cast<std::uint64_t>(text.size());
    hash.add(&count, sizeof(count));
    if (!text.empty()) hash.add(text.data(), text.size());
}

TerrainSurface material(float height) {
    if (!std::isfinite(height)) return TerrainSurface::unknown;
    return height > 0 ? TerrainSurface::land : TerrainSurface::water;
}

float smoothWeight(float distance) {
    const auto fraction = std::clamp(distance * 0.5F, 0.0F, 1.0F);
    return fraction * fraction * (3.0F - 2.0F * fraction);
}

class InvalidRegionalRaster : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

float heightUnit(GDALRasterBand& band, const OGRSpatialReference* reference) {
    const auto* name = band.GetUnitType();
    std::string unit = name ? name : "";
    std::ranges::transform(unit, unit.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (unit.empty() && reference && reference->IsCompound()) {
        const auto scale = reference->GetTargetLinearUnits("VERT_CS");
        if (std::isfinite(scale) && scale > 0.0) return static_cast<float>(scale);
        throw InvalidRegionalRaster("Invalid regional elevation vertical CRS");
    }
    if (unit.empty() || unit == "m" || unit == "meter" || unit == "meters" ||
        unit == "metre" || unit == "metres") return 1.0F;
    if (unit == "ft" || unit == "foot" || unit == "feet" || unit == "international foot" ||
        unit == "international feet") return 0.3048F;
    if (unit == "ftus" || unit == "us-ft" || unit == "us survey foot" ||
        unit == "us survey feet" || unit == "u.s. survey foot" || unit == "us_survey_foot") return 1200.0F / 3937.0F;
    throw InvalidRegionalRaster("Unsupported regional elevation height unit: " + unit);
}

struct Observation {
    float height{std::numeric_limits<float>::quiet_NaN()};
    float weight{};
};

using ObservationGrid = std::array<Observation, HeightTile::side * HeightTile::side>;

// The coordinates of a tile's columns and rows, including the halo.
struct TileLattice {
    std::array<Point, HeightTile::side> projected;
    std::array<GeoPoint, HeightTile::side> geographic;

    explicit TileLattice(TerrainTileId id) {
        for (int index = 0; index < HeightTile::side; ++index) {
            const int knot = index - HeightTile::halo;
            projected[index] = terrainTileSample(id, knot, knot);
            geographic[index] = toGeographic(projected[index]);
        }
    }
};

// Each normalization owns its reader. This small cache shares reads between
// adjacent knots without retaining a raster-sized buffer on each worker.
// A pack export decodes the raster instead and shares it between workers.
class RegionalReader {
public:
    RegionalReader(const RegionalReliefRaster& source, TerrainTileId id)
        : input_(open(source, id), GDALClose), toRaster_(nullptr, OGRCoordinateTransformation::DestroyCT), id_(id) {
        const terrain_trace::Scope setup("regional_raster_metadata", id_);
        if (!input_) throw std::runtime_error("Cannot open regional elevation raster " + source.raster().path.string());
        const auto netcdf = source.raster().path.extension() == ".nc";
        const auto width = input_->GetRasterXSize();
        const auto height = input_->GetRasterYSize();
        if (width < 1 || width > maxRasterDimension || height < 1 || height > maxRasterDimension ||
            input_->GetGeoTransform(affine_.data()) != CE_None ||
            !std::ranges::all_of(affine_, [](double value) { return std::isfinite(value); }) ||
            (input_->GetRasterCount() != 1 &&
             (input_->GetRasterCount() != 2 || input_->GetRasterBand(2)->GetColorInterpretation() != GCI_AlphaBand))) {
            throw InvalidRegionalRaster("Invalid regional elevation raster " + source.raster().path.string());
        }

        const auto* reference = input_->GetSpatialRef();
        if (source.provider == ReliefProvider::gebco && !nativeGebcoGrid(*input_, affine_)) {
            throw InvalidRegionalRaster("Invalid native GEBCO grid " + source.raster().path.string());
        }
        if (netcdf && source.provider == ReliefProvider::etopo && (!reference || reference->IsGeographic())) {
            restoreEtopoCellCenters(*input_, affine_);
        }
        if (!GDALInvGeoTransform(affine_.data(), inverse_.data())) {
            throw InvalidRegionalRaster("Invalid regional elevation transform");
        }

        OGRSpatialReference geographic, world;
        if (geographic.importFromEPSG(4326) != OGRERR_NONE || world.importFromEPSG(3857) != OGRERR_NONE) {
            throw std::runtime_error("Cannot initialize regional elevation projection");
        }
        geographic.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        world.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        OGRSpatialReference horizontal = reference ? *reference : geographic;
        horizontal.SetAxisMappingStrategy(OAMS_TRADITIONAL_GIS_ORDER);
        if ((!reference && !netcdf) || horizontal.StripVertical() != OGRERR_NONE ||
            horizontal.DemoteTo2D(nullptr) != OGRERR_NONE || (!horizontal.IsGeographic() && !horizontal.IsProjected())) {
            throw InvalidRegionalRaster("Invalid regional elevation coordinate reference");
        }

        const bool nativeGeographic = horizontal.IsSame(&geographic);
        webMercator_ = horizontal.IsSame(&world);
        geographicPeriod_ = horizontal.IsGeographic() ?
            2.0 * std::numbers::pi / horizontal.GetAngularUnits() : 0.0;
        if (!nativeGeographic && !webMercator_) {
            toRaster_.reset(OGRCreateCoordinateTransformation(&geographic, &horizontal));
            if (!toRaster_) throw std::runtime_error("Cannot transform to regional elevation coordinates");
        }

        double x, y;
        GDALApplyGeoTransform(affine_.data(), width * 0.5, height * 0.5, &x, &y);
        centerX_ = x;
        const auto axisUnits = horizontal.IsGeographic() ?
            horizontal.GetAngularUnits() * metersPerDegree * 180.0 / std::numbers::pi : horizontal.GetLinearUnits();
        const auto spacing = std::max(std::hypot(affine_[1], affine_[4]), std::hypot(affine_[2], affine_[5]));
        const auto latitude = webMercator_ ? toGeographic({x, y}).latitude : 0.0;
        const auto metres = axisUnits * spacing * std::cos(latitude * std::numbers::pi / 180.0);
        if (!std::isfinite(metres) || metres < 0.001 || metres > worldWidth) {
            throw InvalidRegionalRaster("Invalid regional elevation resolution");
        }
        resolution = static_cast<float>(metres);

        elevation_ = input_->GetRasterBand(1);
        if (GDALDataTypeIsComplex(elevation_->GetRasterDataType())) {
            throw InvalidRegionalRaster("Invalid regional elevation values");
        }
        width_ = width;
        height_ = height;
        const auto unit = heightUnit(*elevation_, reference);
        scale_ = elevation_->GetScale() * unit;
        offset_ = elevation_->GetOffset() * unit;
        int hasNoData{};
        noData_ = elevation_->GetNoDataValue(&hasNoData);
        hasNoData_ = hasNoData != 0;
        if (!std::isfinite(scale_) || !std::isfinite(offset_)) throw InvalidRegionalRaster("Invalid regional elevation scale");
        auto maskFlags = elevation_->GetMaskFlags();
        if ((maskFlags & (GMF_ALL_VALID | GMF_NODATA)) == 0) mask_ = elevation_->GetMaskBand();
        if (input_->GetRasterCount() == 2) alpha_ = input_->GetRasterBand(2);
        landOnly_ = source.raster().landOnly;
        hasGaps_ = mask_ || alpha_ || hasNoData_ || landOnly_;
    }

    // Read the whole raster and close its file. Any number of threads can
    // then sample it, since sampling no longer changes the reader.
    void decode() {
        const terrain_trace::Scope decoding("regional_raster_decode", id_);
        const auto count = static_cast<std::size_t>(width_) * height_;
        std::vector<std::uint8_t> mask, alpha;
        const auto read = [&](GDALRasterBand* band, auto& data, GDALDataType type) {
            if (!band) return true;
            data.resize(count);
            return band->RasterIO(GF_Read, 0, 0, width_, height_, data.data(), width_, height_, type,
                                  0, 0, nullptr) == CE_None;
        };
        if (!read(elevation_, decoded_, GDT_Float32) || !read(mask_, mask, GDT_Byte) || !read(alpha_, alpha, GDT_Byte)) {
            throw std::runtime_error("Cannot read regional elevation raster");
        }
        for (std::size_t i = 0; i < count; ++i) {
            decoded_[i] = elevation(decoded_[i], mask.empty() || mask[i] != 0, alpha.empty() || alpha[i] != 0);
        }
        if (hasGaps_) markGaps();
        elevation_ = mask_ = alpha_ = nullptr;
        input_.reset();
    }

    [[nodiscard]] std::size_t decodedBytes() const { return decoded_.size() * sizeof(float) + nearGap_.size(); }

    Observation sample(Point position, GeoPoint geographic) {
        double col, row;
        if (!locate(position, geographic, col, row)) return {};
        return observe(col, row, [this](int x, int y) { return pixel(x, y); });
    }

    // The same samples as above, from a decoded raster.
    [[nodiscard]] Observation decodedSample(Point position, GeoPoint geographic) const {
        double col, row;
        if (!locate(position, geographic, col, row)) return {};
        return observe(col, row, [this](int x, int y) { return decoded_[index(x, y)]; });
    }

    // Sample every knot of a tile from a decoded raster. The usual crop is an
    // unrotated grid in the lattice's own coordinates. Its columns then depend
    // on x alone and its rows on y alone, so each is located once.
    void sampleLattice(const TileLattice& lattice, ObservationGrid& grid) const {
        if (toRaster_ || inverse_[2] != 0.0 || inverse_[4] != 0.0) {
            for (int y = 0; y < HeightTile::side; ++y) {
                for (int x = 0; x < HeightTile::side; ++x) {
                    grid[y * HeightTile::side + x] = decodedSample(
                        {lattice.projected[x].x, lattice.projected[y].y},
                        {lattice.geographic[x].longitude, lattice.geographic[y].latitude});
                }
            }
            return;
        }
        LatticeAxis columns, rows;
        for (int i = 0; i < HeightTile::side; ++i) {
            double col, row;
            // The lattice is symmetric: knot i gives both column i and row i.
            toPixels(lattice.projected[i], lattice.geographic[i], col, row);
            columns.add(i, col, width_);
            rows.add(i, row, height_);
        }
        for (int j = 0; j < rows.count; ++j) sampleRow(columns, rows, j, grid);
    }

    float resolution{};

private:
    // Fractional pixel coordinates. False if they lie outside the raster.
    bool locate(Point position, GeoPoint geographic, double& col, double& row) const {
        return toPixels(position, geographic, col, row) && inside(col, width_) && inside(row, height_);
    }

    static bool inside(double at, int size) {
        constexpr double epsilon = 1e-7;
        return at >= -epsilon && at <= size + epsilon;
    }

    bool toPixels(Point position, GeoPoint geographic, double& col, double& row) const {
        double x = position.x;
        double y = position.y;
        if (webMercator_) {
            x = nearestWorldCopy(position, centerX_).x;
        } else {
            x = geographic.longitude;
            y = geographic.latitude;
            if (toRaster_) {
                const std::lock_guard lock(transforming_);
                if (!toRaster_->Transform(1, &x, &y)) return false;
            }
            if (geographicPeriod_ > 0.0) x = centerX_ + std::remainder(x - centerX_, geographicPeriod_);
        }
        GDALApplyGeoTransform(inverse_.data(), x, y, &col, &row);
        return true;
    }

    template<class Pixel>
    Observation observe(double col, double row, const Pixel& pixel) const {
        const int nearestX = std::clamp(static_cast<int>(std::floor(col)), 0, width_ - 1);
        const int nearestY = std::clamp(static_cast<int>(std::floor(row)), 0, height_ - 1);
        const auto nearest = pixel(nearestX, nearestY);
        const auto reference = material(nearest);
        if (reference == TerrainSurface::unknown || (landOnly_ && reference != TerrainSurface::land)) return {};

        const auto lowerX = static_cast<int>(std::floor(col - 0.5));
        const auto lowerY = static_cast<int>(std::floor(row - 0.5));
        const auto fractionX = static_cast<float>(col - 0.5 - lowerX);
        const auto fractionY = static_cast<float>(row - 0.5 - lowerY);
        float result{}, total{};
        for (int dy = 0; dy <= 1; ++dy) {
            for (int dx = 0; dx <= 1; ++dx) {
                const auto height = pixel(std::clamp(lowerX + dx, 0, width_ - 1),
                                          std::clamp(lowerY + dy, 0, height_ - 1));
                // Renormalize the kernel within the nearest valid material.
                if (material(height) != reference) continue;
                const auto weight = (dx ? fractionX : 1.0F - fractionX) * (dy ? fractionY : 1.0F - fractionY);
                result += height * weight;
                total += weight;
            }
        }

        // Fade only at the boundary of source support, in source pixels.
        // This window is independent of the target tile and its LOD.
        double distance = std::min({col, row, width_ - col, height_ - row, 2.0});
        if (hasGaps_) {
            for (int j = std::max(0, nearestY - 2); j <= std::min(height_ - 1, nearestY + 2); ++j) {
                for (int i = std::max(0, nearestX - 2); i <= std::min(width_ - 1, nearestX + 2); ++i) {
                    const auto toCell = std::max({0.0, i - col, col - i - 1.0, j - row, row - j - 1.0});
                    if (toCell >= distance) continue;
                    const auto neighbor = material(pixel(i, j));
                    if (neighbor == TerrainSurface::unknown || (landOnly_ && neighbor != TerrainSurface::land)) {
                        distance = toCell;
                    }
                }
            }
        }
        return {total > 0 ? result / total : nearest, smoothWeight(static_cast<float>(distance))};
    }

    // Where the lattice crosses one axis of the raster. Knots outside are left out.
    struct LatticeAxis {
        int count{};
        std::array<int, HeightTile::side> knot, nearest, lower, upper;
        std::array<float, HeightTile::side> fraction;
        std::array<double, HeightTile::side> position, edge;

        void add(int i, double at, int size) {
            if (!inside(at, size)) return;
            const auto below = static_cast<int>(std::floor(at - 0.5));
            knot[count] = i;
            nearest[count] = std::clamp(static_cast<int>(std::floor(at)), 0, size - 1);
            lower[count] = std::clamp(below, 0, size - 1);
            upper[count] = std::clamp(below + 1, 0, size - 1);
            fraction[count] = static_cast<float>(at - 0.5 - below);
            position[count] = at;
            edge[count] = std::min(at, size - at);
            ++count;
        }
    };

    // One lattice row of observe(). Gathering the pixels first leaves loops
    // over plain arrays, which the compiler turns into vector instructions.
    void sampleRow(const LatticeAxis& columns, const LatticeAxis& rows, int j, ObservationGrid& grid) const {
        using Line = std::array<float, HeightTile::side>;
        const auto count = columns.count;
        const auto gather = [&](const std::array<int, HeightTile::side>& at, int row, Line& line) {
            const auto* pixels = decoded_.data() + index(0, row);
            for (int i = 0; i < count; ++i) line[i] = pixels[at[i]];
        };
        Line nearest, northwest, northeast, southwest, southeast, sum, total;
        gather(columns.nearest, rows.nearest[j], nearest);
        gather(columns.lower, rows.lower[j], northwest);
        gather(columns.upper, rows.lower[j], northeast);
        gather(columns.lower, rows.upper[j], southwest);
        gather(columns.upper, rows.upper[j], southeast);
        const float down = rows.fraction[j];
        const float up = 1.0F - down;
        for (int i = 0; i < count; ++i) {
            const float right = columns.fraction[i];
            const float left = 1.0F - right;
            const bool land = nearest[i] > 0;
            // Renormalize the kernel within the nearest valid material.
            // A missing height compares false on both sides.
            const auto kernel = [land](float height, float weight) {
                return (land ? height > 0 : height <= 0) ? weight : 0.0F;
            };
            const auto height = [](float value) { return value == value ? value : 0.0F; };
            const float a = kernel(northwest[i], left * up);
            const float b = kernel(northeast[i], right * up);
            const float c = kernel(southwest[i], left * down);
            const float d = kernel(southeast[i], right * down);
            sum[i] = height(northwest[i]) * a + height(northeast[i]) * b +
                     height(southwest[i]) * c + height(southeast[i]) * d;
            total[i] = a + b + c + d;
        }
        for (int i = 0; i < count; ++i) {
            if (!std::isfinite(nearest[i]) || (landOnly_ && !(nearest[i] > 0))) continue;
            double distance = std::min({columns.edge[i], rows.edge[j], 2.0});
            if (hasGaps_ && nearGap_[index(columns.nearest[i], rows.nearest[j])]) {
                distance = gapDistance(columns.position[i], rows.position[j],
                                       columns.nearest[i], rows.nearest[j], distance);
            }
            grid[rows.knot[j] * HeightTile::side + columns.knot[i]] = {
                total[i] > 0 ? sum[i] / total[i] : nearest[i], smoothWeight(static_cast<float>(distance))};
        }
    }

    double gapDistance(double col, double row, int nearestX, int nearestY, double distance) const {
        for (int j = std::max(0, nearestY - 2); j <= std::min(height_ - 1, nearestY + 2); ++j) {
            for (int i = std::max(0, nearestX - 2); i <= std::min(width_ - 1, nearestX + 2); ++i) {
                const auto toCell = std::max({0.0, i - col, col - i - 1.0, j - row, row - j - 1.0});
                if (toCell < distance && unsupported(decoded_[index(i, j)])) distance = toCell;
            }
        }
        return distance;
    }

    [[nodiscard]] bool unsupported(float height) const {
        const auto surface = material(height);
        return surface == TerrainSurface::unknown || (landOnly_ && surface != TerrainSurface::land);
    }

    // Mark the pixels within two of one without support. Samples elsewhere
    // need not search their surroundings.
    void markGaps() {
        std::vector<std::uint8_t> gaps(decoded_.size());
        for (int y = 0; y < height_; ++y) {
            for (int x = 0; x < width_; ++x) {
                if (!unsupported(decoded_[index(x, y)])) continue;
                const auto first = std::max(0, x - 2);
                std::fill_n(gaps.begin() + static_cast<std::ptrdiff_t>(index(first, y)),
                            std::min(width_ - 1, x + 2) - first + 1, std::uint8_t{1});
            }
        }
        nearGap_.assign(gaps.size(), 0);
        for (int y = 0; y < height_; ++y) {
            auto* output = nearGap_.data() + index(0, y);
            for (int j = std::max(0, y - 2); j <= std::min(height_ - 1, y + 2); ++j) {
                const auto* line = gaps.data() + index(0, j);
                for (int x = 0; x < width_; ++x) output[x] |= line[x];
            }
        }
    }

    [[nodiscard]] std::size_t index(int x, int y) const { return static_cast<std::size_t>(y) * width_ + x; }

    // Metres, or not a number where the raster has no usable elevation.
    [[nodiscard]] float elevation(float raw, bool masked, bool opaque) const {
        const auto height = raw * scale_ + offset_;
        if ((hasNoData_ && raw == static_cast<float>(noData_)) || !masked || !opaque ||
            !std::isfinite(height) || std::abs(height) > 12'000) {
            return std::numeric_limits<float>::quiet_NaN();
        }
        return static_cast<float>(height);
    }

    static constexpr int blockSide = 32;
    struct Block {
        int x{-1}, y{-1}, width{};
        std::uint64_t lastUsed{};
        std::array<float, blockSide * blockSide> samples;
        std::array<std::uint8_t, blockSide * blockSide> mask;
        std::array<std::uint8_t, blockSide * blockSide> alpha;
    };

    static GDALDataset* open(const RegionalReliefRaster& source, TerrainTileId id) {
        {
            const terrain_trace::Scope registration("gdal_registration_wait", id);
            registerGdalDrivers();
        }
        const terrain_trace::Scope opening("regional_raster_open", id);
        const auto netcdf = source.raster().path.extension() == ".nc";
        const std::array drivers{netcdf ? "netCDF" : "GTiff", static_cast<const char*>(nullptr)};
        return static_cast<GDALDataset*>(GDALOpenEx(chart::platform::narrow(source.raster().path).c_str(), GDAL_OF_RASTER | GDAL_OF_READONLY,
                                                  drivers.data(), nullptr, nullptr));
    }

    float pixel(int x, int y) {
        const auto bx = x / blockSide * blockSide;
        const auto by = y / blockSide * blockSide;
        auto block = blocks_.begin() + lastBlock_;
        if (block->x != bx || block->y != by) {
            block = std::ranges::find_if(blocks_, [bx, by](const Block& item) {
                return item.x == bx && item.y == by;
            });
        }
        if (block == blocks_.end()) {
            block = std::ranges::min_element(blocks_, {}, &Block::lastUsed);
            const auto width = std::min(blockSide, width_ - bx);
            const auto height = std::min(blockSide, height_ - by);
            const auto read = [bx, by, width, height](GDALRasterBand* band, auto* data, GDALDataType type) {
                return !band || band->RasterIO(GF_Read, bx, by, width, height, data,
                                               width, height, type, 0, 0, nullptr) == CE_None;
            };
            const auto started = terrain_trace::now();
            if (!read(elevation_, block->samples.data(), GDT_Float32) ||
                !read(mask_, block->mask.data(), GDT_Byte) || !read(alpha_, block->alpha.data(), GDT_Byte)) {
                throw std::runtime_error("Cannot read regional elevation raster block");
            }
            terrain_trace::duration("regional_raster_block_read", started, id_,
                static_cast<std::int64_t>(width) * height * (sizeof(float) + (mask_ != nullptr) + (alpha_ != nullptr)));
            block->x = bx;
            block->y = by;
            block->width = width;
        }
        lastBlock_ = static_cast<std::size_t>(block - blocks_.begin());
        block->lastUsed = ++use_;
        const auto i = static_cast<std::size_t>((y - by) * block->width + x - bx);
        return elevation(block->samples[i], !mask_ || block->mask[i] != 0, !alpha_ || block->alpha[i] != 0);
    }

    Dataset input_;
    Transform toRaster_;
    mutable std::mutex transforming_;
    TerrainTileId id_;
    GDALRasterBand* elevation_{}, *mask_{}, *alpha_{};
    std::array<double, 6> affine_{}, inverse_{};
    std::array<Block, 8> blocks_;
    std::size_t lastBlock_{};
    std::uint64_t use_{};
    int width_{}, height_{};
    double centerX_{}, geographicPeriod_{}, scale_{}, offset_{}, noData_{};
    bool webMercator_{}, hasNoData_{}, landOnly_{}, hasGaps_{};
    std::vector<float> decoded_;
    std::vector<std::uint8_t> nearGap_;
};

// Export workers revisit each crop from many neighboring tiles. Decode it
// once and share the samples until newer crops need the memory.
class PackRasters {
public:
    using Raster = std::shared_ptr<const RegionalReader>;

    explicit PackRasters(std::size_t maximumBytes) : maximumBytes_(maximumBytes) {}

    // Empty if the file is no longer the registered raster.
    Raster acquire(const RegionalReliefRaster& source, TerrainTileId id) {
        // Inventory queries share one record per raster. An entry keeps its
        // record alive, so no other raster can take the same address.
        const auto* key = &source.raster();
        std::promise<Raster> decoding;
        std::shared_future<Raster> result;
        bool added{};
        {
            const std::lock_guard lock(mutex_);
            auto found = entries_.find(key);
            added = found == entries_.end();
            if (added) {
                recent_.push_front({source, decoding.get_future().share()});
                found = entries_.emplace(key, recent_.begin()).first;
            } else {
                recent_.splice(recent_.begin(), recent_, found->second);
            }
            result = found->second->raster;
        }
        if (added) {
            // Other workers that need this crop wait for the same read.
            std::size_t bytes{};
            try {
                auto raster = load(source, id);
                if (raster) bytes = raster->decodedBytes();
                decoding.set_value(std::move(raster));
            } catch (...) {
                decoding.set_exception(std::current_exception());
            }
            retain(key, bytes);
        }
        return result.get();
    }

private:
    struct Entry {
        RegionalReliefRaster source;
        std::shared_future<Raster> raster;
        std::size_t bytes{};
        bool loaded{};
    };

    static Raster load(const RegionalReliefRaster& source, TerrainTileId id) {
        // Checking on both sides of the read ties the decoded samples to the
        // registered content. Later changes to the file cannot reach them.
        const auto registered = [&] { return rawIdentity(source.raster()) == source.raster().identity; };
        if (!registered()) return {};
        auto raster = std::make_shared<RegionalReader>(source, id);
        raster->decode();
        return registered() ? raster : nullptr;
    }

    void retain(const ReliefRaster* key, std::size_t bytes) {
        std::list<Entry> evicted;
        const std::lock_guard lock(mutex_);
        auto& entry = *entries_.at(key);
        entry.bytes = bytes;
        entry.loaded = true;
        bytes_ += bytes;
        for (auto oldest = recent_.end(); bytes_ > maximumBytes_ && oldest != recent_.begin();) {
            const auto item = --oldest;
            if (!item->loaded) continue;
            ++oldest;
            bytes_ -= item->bytes;
            entries_.erase(&item->source.raster());
            evicted.splice(evicted.end(), recent_, item);
        }
    }

    const std::size_t maximumBytes_;
    std::mutex mutex_;
    std::list<Entry> recent_; // Latest use first.
    std::unordered_map<const ReliefRaster*, std::list<Entry>::iterator> entries_;
    std::size_t bytes_{};
};

} // namespace

std::optional<ReliefProvider> regionalTerrainProvider(const ReliefRaster& raster) noexcept {
    if (!raster.footprint.empty() || raster.identity.empty()) return {};
    const auto& path = chart::platform::narrow(raster.path);
    const bool tiff = path.ends_with(".tif") || path.ends_with(".tiff");
    if (raster.landOnly && raster.kind == ReliefRasterKind::landDem && tiff && raster.datum.id == "EGM2008") {
        for (const auto provider : {ReliefProvider::copernicus30, ReliefProvider::copernicus90}) {
            if (raster.source == reliefProviderInfo(provider).name) return provider;
        }
    }
    if (raster.kind != ReliefRasterKind::regional || raster.landOnly) return {};
    if (raster.source == "ETOPO 2022" && raster.datum.id == "EGM2008" && (path.ends_with(".nc") || tiff)) {
        return ReliefProvider::etopo;
    }
    if (raster.source == "GEBCO 2026" && raster.datum.id == "regional:GEBCO:2026_NOMINAL_MSL" &&
        raster.nativePreview == ReliefNativePreview::combined && path.ends_with(".nc")) {
        return ReliefProvider::gebco;
    }
    if (!tiff || raster.nativePreview != ReliefNativePreview::combined) return {};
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

const ReliefRaster* regionalTerrainRaster(const RegionalReliefInputs& inputs) noexcept {
    const auto candidate = std::ranges::find_if(inputs.rasters, eligible);
    return candidate != inputs.rasters.end() ? &candidate->raster() : nullptr;
}

namespace {

using SourceDatabase = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using SourceStatement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

void checkCatalog(sqlite3* db, int result) {
    if (result != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(db));
}

void catalogSql(sqlite3* db, const char* sql) {
    checkCatalog(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr));
}

SourceStatement catalogStatement(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt{};
    const auto status = sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    SourceStatement result(stmt, sqlite3_finalize);
    checkCatalog(db, status);
    return result;
}

SourceDatabase openCatalog(const fs::path& path, std::chrono::milliseconds wait = std::chrono::milliseconds(150)) {
    fs::create_directories(path.parent_path());
    sqlite3* connection{};
    const auto status = sqlite3_open_v2(chart::platform::narrow(path).c_str(), &connection, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE |
                                                                  SQLITE_OPEN_NOMUTEX, nullptr);
    SourceDatabase db(connection, sqlite3_close);
    if (!db) throw std::runtime_error("Cannot allocate regional source catalog connection");
    checkCatalog(db.get(), status);
    checkCatalog(db.get(), sqlite3_busy_timeout(db.get(), static_cast<int>(wait.count())));
    sqlite3_limit(db.get(), SQLITE_LIMIT_LENGTH, 64 * 1024);
    catalogSql(db.get(), "PRAGMA trusted_schema = OFF;"
               "PRAGMA journal_mode = WAL;"
               "PRAGMA synchronous = NORMAL;"
               "PRAGMA wal_autocheckpoint = 128;"
               "PRAGMA journal_size_limit = 524288");
    catalogSql(db.get(), "CREATE TABLE IF NOT EXISTS source_catalog ("
               " path TEXT PRIMARY KEY NOT NULL, identity TEXT NOT NULL, provider INTEGER NOT NULL,"
               " source TEXT NOT NULL, datum TEXT NOT NULL, zoom INTEGER NOT NULL, x INTEGER NOT NULL, y INTEGER NOT NULL,"
               " coverage INTEGER NOT NULL, preview INTEGER NOT NULL, revision INTEGER NOT NULL) STRICT;"
               "CREATE INDEX IF NOT EXISTS source_catalog_revision ON source_catalog(revision)");
    return db;
}

std::optional<fs::path> relativeSourcePath(const fs::path& path, const fs::path& cache) {
    const auto relative = path.lexically_normal().lexically_relative(cache.lexically_normal());
    if (relative.empty() || relative.is_absolute() || *relative.begin() == "..") return {};
    return relative;
}

void catalogText(sqlite3* db, sqlite3_stmt* stmt, int column, std::string_view value) {
    checkCatalog(db, sqlite3_bind_text64(stmt, column, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
}

std::string catalogText(sqlite3_stmt* stmt, int column) {
    const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(stmt, column));
    const auto bytes = sqlite3_column_bytes(stmt, column);
    return value && bytes > 0 ? std::string(value, static_cast<std::size_t>(bytes)) : std::string{};
}

void invalidateDomain(std::set<TerrainTileId>& changed, TerrainTileId domain) {
    const auto count = 1 << domain.zoom;
    for (int y = std::max(0, domain.y - 1); y <= std::min(count - 1, domain.y + 1); ++y) {
        for (int x = domain.x - 1; x <= domain.x + 1; ++x) {
            changed.insert({domain.zoom, (x + count) % count, y});
        }
    }
}

} // namespace

struct RegionalTerrainInventory::Impl {
    std::vector<TerrainTileId> matchingDomains(Bounds footprint, bool sourcePadding,
                                                int maxZoom = maximumTerrainZoom, bool firstOnly = false) const {
        std::set<TerrainTileId> result;
        auto west = footprint.west / worldWidth + 0.5;
        auto east = footprint.east / worldWidth + 0.5;
        const auto north = 0.5 - footprint.north / worldWidth;
        const auto south = 0.5 - footprint.south / worldWidth;
        if (east - west >= 1.0) {
            west = 0.0;
            east = 1.0;
        } else {
            const auto world = std::floor(west);
            west -= world;
            east -= world;
        }
        for (int zoom = 1; zoom <= maxZoom; ++zoom) {
            const auto count = 1 << zoom;
            const auto& level = levels[zoom];
            if (level.empty()) continue;
            const auto padding = sourcePadding ? 0.25 / count : 0.0;
            const auto [firstY, lastY] = indexRange(north - padding, south + padding, count);
            for (const int wrap : {-1, 0, 1}) {
                if (east + wrap + padding < 0.0 || west + wrap - padding > 1.0) continue;
                const auto [firstX, lastX] = indexRange(west + wrap - padding, east + wrap + padding, count);
                for (auto entry = level.lower_bound({zoom, firstX, firstY});
                     entry != level.end() && entry->first.x <= lastX; ++entry) {
                    const auto id = entry->first;
                    if (id.y < firstY || id.y > lastY) continue;
                    if (firstOnly) return {id};
                    result.insert(id);
                }
            }
        }
        return {result.begin(), result.end()};
    }

    std::vector<TerrainTileId> matchingSourceDomains(TerrainTileId id, bool firstOnly = false) const {
        return matchingDomains(paddedDomain(id, 1.0 / HeightTile::intervals), true,
                               std::min(id.zoom + 3, maximumTerrainZoom), firstOnly);
    }

    bool registerSource(TerrainTileId domain, const RegionalReliefRaster& source) {
        auto& entry = levels[domain.zoom][domain];
        if (const auto prior = entry.find(source); prior != entry.end()) {
            if (sameRaster(*prior, source)) return false;
            entry.erase(prior);
        }
        entry.insert(source);
        hasRegisteredSources.store(true);
        return true;
    }

    struct Entry {
        TerrainTileId domain;
        RegionalReliefRaster source;
    };
    // The record owns the only absolute path, including after replacement
    // while a composition job still holds an older inventory snapshot.
    struct ByPath {
        bool operator()(const RegionalReliefRaster& a, const RegionalReliefRaster& b) const {
            return a.path() < b.path();
        }
    };
    using Sources = std::set<RegionalReliefRaster, ByPath>;
    std::array<std::map<TerrainTileId, Sources>, maximumTerrainZoom + 1> levels;
    std::atomic<bool> hasRegisteredSources{};
    mutable std::shared_mutex mutex;
    fs::path cache;
    ReliefProviderSelection providers;
    std::map<fs::path, Entry> pending;
    std::mutex refreshMutex;
    SourceDatabase database{nullptr, sqlite3_close};
    sqlite3_int64 revision{};

    Impl(fs::path path, ReliefProviderSelection selection) : cache(std::move(path)), providers(selection) {}

    fs::path catalogPath() const { return cache / "relief-v1" / "source-catalog.sqlite3"; }

    std::map<fs::path, Entry> pendingChanges() const {
        const std::shared_lock lock(mutex);
        return pending;
    }

    // Requires an exclusive lock on the mutex.
    void forgetPending(const std::map<fs::path, Entry>& saved) {
        for (const auto& [path, entry] : saved) {
            const auto current = pending.find(path);
            if (current != pending.end() && sameRaster(current->second.source, entry.source)) pending.erase(current);
        }
    }

    static void persist(sqlite3* db, const std::map<fs::path, Entry>& changes, std::stop_token stop) {
        catalogSql(db, "BEGIN IMMEDIATE");
        const auto rollback = [db](sqlite3*) {
            if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        };
        const std::unique_ptr<sqlite3, decltype(rollback)> transaction(db, rollback);
        const auto newest = catalogStatement(db, "SELECT coalesce(max(revision), 0) FROM source_catalog");
        if (sqlite3_step(newest.get()) != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(db));
        const auto nextRevision = sqlite3_column_int64(newest.get(), 0) + 1;
        const auto insert = catalogStatement(db,
            "INSERT INTO source_catalog VALUES (?1,?2,?3,?4,?5,?6,?7,?8,?9,?10,?11)"
            " ON CONFLICT(path) DO UPDATE SET identity=excluded.identity, provider=excluded.provider,"
            " source=excluded.source, datum=excluded.datum, zoom=excluded.zoom, x=excluded.x, y=excluded.y,"
            " coverage=excluded.coverage, preview=excluded.preview, revision=excluded.revision"
            " WHERE source_catalog.identity <> excluded.identity OR source_catalog.provider <> excluded.provider"
            " OR source_catalog.datum <> excluded.datum");
        for (const auto& [relative, entry] : changes) {
            if (stop.stop_requested()) return;
            const auto& raster = entry.source.raster();
            if (rawIdentity(raster, stop) != raster.identity) continue;
            auto* statement = insert.get();
            catalogText(db, statement, 1, relative.generic_string());
            catalogText(db, statement, 2, raster.identity);
            catalogText(db, statement, 4, raster.source);
            catalogText(db, statement, 5, raster.datum.id);
            checkCatalog(db, sqlite3_bind_int(statement, 3, static_cast<int>(entry.source.provider)));
            checkCatalog(db, sqlite3_bind_int(statement, 6, entry.domain.zoom));
            checkCatalog(db, sqlite3_bind_int(statement, 7, entry.domain.x));
            checkCatalog(db, sqlite3_bind_int(statement, 8, entry.domain.y));
            checkCatalog(db, sqlite3_bind_int(statement, 9, static_cast<int>(raster.coverage)));
            checkCatalog(db, sqlite3_bind_int(statement, 10, static_cast<int>(raster.nativePreview)));
            checkCatalog(db, sqlite3_bind_int64(statement, 11, nextRevision));
            if (sqlite3_step(statement) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));
            checkCatalog(db, sqlite3_reset(statement));
        }
        catalogSql(db, "COMMIT");
    }
};

RegionalTerrainInventory::RegionalTerrainInventory(fs::path cacheDirectory, ReliefProviderSelection providers)
    : impl_(std::make_unique<Impl>(std::move(cacheDirectory), providers)) {}
RegionalTerrainInventory::~RegionalTerrainInventory() = default;

std::vector<TerrainTileId> RegionalTerrainInventory::registerSources(std::span<const RegionalReliefInputs> inputs) {
    std::set<TerrainTileId> changed;
    const std::unique_lock lock(impl_->mutex);
    for (const auto& item : inputs) {
        for (const auto& source : item.rasters) {
            if (!eligible(source) || !impl_->providers[static_cast<std::size_t>(source.provider)]) continue;
            const auto domain = sourceDomain(source.raster(), item.tile);
            if (domain.zoom < 1 || !validTerrainTileId(domain) || !impl_->registerSource(domain, source)) continue;
            if (!impl_->cache.empty()) {
                if (auto relative = relativeSourcePath(source.raster().path, impl_->cache)) {
                    impl_->pending.insert_or_assign(std::move(*relative), Impl::Entry{domain, source});
                }
            }
            // Neighboring tiles consume the same canonical halo samples.
            invalidateDomain(changed, domain);
        }
    }
    return {changed.begin(), changed.end()};
}

std::vector<TerrainTileId> RegionalTerrainInventory::refresh(std::stop_token stop) {
    if (impl_->cache.empty() || stop.stop_requested()) return {};
    const std::lock_guard worker(impl_->refreshMutex);
    const auto pending = impl_->pendingChanges();
    try {
        if (!impl_->database) {
            const auto path = impl_->catalogPath();
            std::error_code error;
            if (pending.empty() && !fs::is_regular_file(path, error)) return {};
            impl_->database = openCatalog(path);
        }
        if (!pending.empty()) Impl::persist(impl_->database.get(), pending, stop);

        auto* db = impl_->database.get();
        const auto query = catalogStatement(db,
            "SELECT path,identity,provider,source,datum,zoom,x,y,coverage,preview,revision"
            " FROM source_catalog WHERE revision>?1 ORDER BY revision");
        checkCatalog(db, sqlite3_bind_int64(query.get(), 1, impl_->revision));
        std::vector<Impl::Entry> fresh;
        sqlite3_int64 revision = impl_->revision;
        int status;
        while (!stop.stop_requested() && (status = sqlite3_step(query.get())) == SQLITE_ROW) {
            revision = sqlite3_column_int64(query.get(), 10);
            const auto provider = sqlite3_column_int(query.get(), 2);
            const TerrainTileId domain{sqlite3_column_int(query.get(), 5), sqlite3_column_int(query.get(), 6),
                                       sqlite3_column_int(query.get(), 7)};
            const auto coverage = sqlite3_column_int(query.get(), 8);
            const auto preview = sqlite3_column_int(query.get(), 9);
            const fs::path relative(catalogText(query.get(), 0));
            if (provider < 0 || std::cmp_greater_equal(provider, reliefProviderCount) ||
                !impl_->providers[static_cast<std::size_t>(provider)] || domain.zoom < 1 || !validTerrainTileId(domain) ||
                coverage < 0 || coverage > static_cast<int>(ReliefRasterCoverage::nonPositive) ||
                preview < 0 || preview > static_cast<int>(ReliefNativePreview::estimatedCoastalWater) ||
                relative.empty() || relative.is_absolute() || *relative.lexically_normal().begin() == "..") continue;
            const auto providerId = static_cast<ReliefProvider>(provider);
            const bool land = reliefProviderInfo(providerId).landOnly;
            RegionalReliefRaster source{providerId, {
                .path = impl_->cache / relative, .landOnly = land,
                .kind = land ? ReliefRasterKind::landDem : ReliefRasterKind::regional,
                .datum = VerticalDatum{catalogText(query.get(), 4)}, .source = catalogText(query.get(), 3),
                .identity = catalogText(query.get(), 1), .coverage = static_cast<ReliefRasterCoverage>(coverage),
                .nativePreview = static_cast<ReliefNativePreview>(preview),
            }};
            if (eligible(source) && rawIdentity(source.raster(), stop) == source.raster().identity) {
                fresh.push_back({domain, std::move(source)});
            }
        }
        if (stop.stop_requested()) return {};
        if (status != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(db));

        std::set<TerrainTileId> changed;
        const std::unique_lock lock(impl_->mutex);
        impl_->forgetPending(pending);
        for (const auto& entry : fresh) {
            const auto relative = relativeSourcePath(entry.source.raster().path, impl_->cache);
            if (relative && impl_->pending.contains(*relative)) continue;
            if (impl_->registerSource(entry.domain, entry.source)) invalidateDomain(changed, entry.domain);
        }
        impl_->revision = revision;
        return {changed.begin(), changed.end()};
    } catch (const std::exception& error) {
        if (!stop.stop_requested()) std::clog << "Regional source catalog: " << error.what() << '\n';
        impl_->database.reset();
        return {};
    }
}

void RegionalTerrainInventory::save(std::stop_token stop) {
    if (impl_->cache.empty()) return;
    const std::lock_guard worker(impl_->refreshMutex);
    const auto pending = impl_->pendingChanges();
    if (pending.empty()) return;
    for (int attempt = 1; !stop.stop_requested(); ++attempt) {
        try {
            const auto db = openCatalog(impl_->catalogPath(), std::chrono::minutes(1));
            Impl::persist(db.get(), pending, stop);
            break;
        } catch (const std::exception& error) {
            // SQLite does not wait when two processes create the catalog.
            if (attempt == 5) throw std::runtime_error(std::string("Cannot save the regional source catalog: ") + error.what());
            std::this_thread::sleep_for(std::chrono::milliseconds(100) * attempt);
        }
    }
    if (stop.stop_requested()) return;
    const std::unique_lock lock(impl_->mutex);
    impl_->forgetPending(pending);
}

RegionalReliefInputs RegionalTerrainInventory::sources(TerrainTileId id) const {
    const terrain_trace::Scope query("regional_source_inventory_query", id);
    RegionalReliefInputs result{{id.zoom, id.x, id.y}, {}};
    if (id.zoom < 1 || !validTerrainTileId(id)) return result;
    const std::shared_lock lock(impl_->mutex);
    auto domains = impl_->matchingSourceDomains(id);
    // Favor domains at or above the target scale. A tiny piece of the
    // lattice should not crowd out spatially broad lower-resolution donors.
    std::ranges::sort(domains, [id](TerrainTileId a, TerrainTileId b) {
        return std::tuple{std::max(a.zoom - id.zoom, 0), -a.zoom, a} <
               std::tuple{std::max(b.zoom - id.zoom, 0), -b.zoom, b};
    });
    std::set<std::basic_string_view<fs::path::value_type>> paths;
    for (const auto domain : domains) {
        const auto& entry = impl_->levels[domain.zoom].at(domain);
        for (const auto& source : entry) {
            if (!paths.insert(source.path().native()).second) continue;
            result.rasters.push_back(source);
            if (result.rasters.size() == maxCandidates) return result;
        }
    }
    return result;
}

bool RegionalTerrainInventory::mayContribute(TerrainTileId id) const {
    if (!impl_->hasRegisteredSources.load() || id.zoom < 1 || !validTerrainTileId(id)) return false;
    const std::shared_lock lock(impl_->mutex);
    return !impl_->matchingSourceDomains(id, true).empty();
}

std::vector<TerrainTileId> RegionalTerrainInventory::detailDomains(Bounds footprint) const {
    const std::shared_lock lock(impl_->mutex);
    if (footprint.valid()) return impl_->matchingDomains(footprint, false);
    std::vector<TerrainTileId> result;
    for (const auto& level : impl_->levels) {
        for (const auto& [id, sources] : level) result.push_back(id);
    }
    return result;
}

std::optional<std::string> regionalTerrainGeneration(const HeightTile& world, const RegionalReliefInputs& inputs,
                                                       bool* replaced, std::stop_token stop) {
    const terrain_trace::Scope generation("regional_source_generation", world.id);
    if (replaced) *replaced = false;
    if (world.id.zoom < 1 || !validTerrainTileId(world.id)) return {};
    const auto candidates = validatedCandidates(inputs, replaced, stop);
    if (candidates.empty()) return {};
    Xxh64 hash;
    addText(hash, normalizationVersion);
    for (const auto& source : candidates) {
        addText(hash, reliefProviderInfo(source.provider).key);
        addText(hash, reliefProviderInfo(source.provider).version);
        // Only the place in the cache enters, so a copied cache keeps its tiles.
        addText(hash, relief_detail::rasterLocation(source.raster().path));
        addText(hash, source.raster().identity);
        addText(hash, source.raster().datum.id);
    }
    addText(hash, world.provenance.source);
    addText(hash, world.provenance.version);
    addText(hash, world.provenance.datum);
    const std::array coordinates{world.id.zoom, world.id.x, world.id.y};
    hash.add(coordinates.data(), sizeof(coordinates));
    hash.add(world.elevations.data(), sizeof(world.elevations));
    // Preserve the published generation hash across the in-memory packing change.
    std::array<TerrainSurface, HeightTile::side * HeightTile::side> surfaces;
    for (std::size_t i = 0; i < surfaces.size(); ++i) surfaces[i] = world.classification[i];
    hash.add(surfaces.data(), sizeof(surfaces));
    const std::array accuracy{world.maximumError, world.provenance.resolutionMetres,
                              world.provenance.uncertaintyMetres, world.provenance.effectiveResolutionMetres};
    hash.add(accuracy.data(), sizeof(accuracy));
    hash.add(&world.provenance.datumStatus, sizeof(world.provenance.datumStatus));
    for (const auto& contribution : world.contributions) {
        addText(hash, contribution.generation.text());
        addText(hash, contribution.datum);
    }
    return std::string(normalizationVersion) + ':' + std::to_string(hash.value());
}

namespace {

struct Candidate {
    RegionalReliefRaster source;
    std::unique_ptr<ObservationGrid> grid; // Sorting candidates must not copy their samples.
    float resolution{-1};
    int scaleClass{};
    float subgridError{};
};

bool sameLayer(const Candidate& a, const Candidate& b) {
    return a.source.provider == b.source.provider && a.source.raster().datum == b.source.raster().datum &&
           a.scaleClass == b.scaleClass;
}

bool compatibleVisualDatum(const Candidate& a, const Candidate& b, TerrainSurface surface) {
    if (a.source.raster().datum == b.source.raster().datum) return true;
    // The admitted combined models are used in a common approximate sea
    // level frame for exploration. This is neither a datum transformation
    // nor evidence that any elevation is authoritative navigational depth.
    if (a.source.raster().landOnly || b.source.raster().landOnly) return surface == TerrainSurface::land;
    const auto& aDatum = a.source.raster().datum.id;
    const auto& bDatum = b.source.raster().datum.id;
    return aDatum == "regional:GEBCO:2026_NOMINAL_MSL" || bDatum == "regional:GEBCO:2026_NOMINAL_MSL";
}

} // namespace

float terrainGeometricError(const HeightTile& tile) {
    const auto height = [&](int x, int y) { return static_cast<float>(tile.displayElevation(HeightTile::sampleIndex(x, y))); };
    float error{};
    for (int y = 0; y <= HeightTile::intervals; ++y) {
        for (int x = 0; x <= HeightTile::intervals; ++x) {
            const bool oddX = x % 2 != 0;
            const bool oddY = y % 2 != 0;
            if (!oddX && !oddY) continue;
            const auto actual = height(x, y);
            const auto first = height(x + (oddY ? oddX : -1), y - oddY);
            const auto second = height(x + (oddY ? -oddX : 1), y + oddY);
            if (actual == HeightTile::noData || first == HeightTile::noData || second == HeightTile::noData) continue;
            error = std::max(error, std::abs(actual - (first + second) * 0.5F));
        }
    }
    return error;
}

static std::shared_ptr<const HeightTile> composeWithReaders(const HeightTile& world, const RegionalReliefInputs& inputs,
                                                        std::stop_token stop, bool* complete,
                                                        RegionalTerrainNames* vocabulary, PackRasters* shared) {
    if (complete) *complete = true;
    if (world.id.zoom < 1 || !validTerrainTileId(world.id) || stop.stop_requested()) return {};
    std::vector<Candidate> candidates;
    const auto box = terrainTileBounds(world.id);
    const auto latitude = toGeographic(box.center()).latitude;
    const auto projectedSpacing = (box.east - box.west) / HeightTile::intervals;
    const auto groundSpacing = projectedSpacing * std::cos(latitude * std::numbers::pi / 180.0);
    const TileLattice lattice(world.id);
    std::exception_ptr error, invalid;
    auto sources = !shared ? validatedCandidates(inputs, nullptr, stop) :
        selectCandidates(inputs, stop, [&](const RegionalReliefRaster& source) {
            try {
                return shared->acquire(source, world.id) != nullptr;
            } catch (const std::exception&) {
                return true; // Reported below, where the source is sampled.
            }
        });
    for (auto& source : sources) {
        if (stop.stop_requested()) return {};
        try {
            std::optional<RegionalReader> local;
            PackRasters::Raster decoded;
            if (shared) {
                decoded = shared->acquire(source, world.id);
                if (!decoded) continue;
            } else {
                local.emplace(source, world.id);
            }
            const auto resolution = decoded ? decoded->resolution : local->resolution;
            const auto sampleAt = [&](Point position, GeoPoint geographic) {
                return decoded ? decoded->decodedSample(position, geographic) : local->sample(position, geographic);
            };
            const terrain_trace::Scope sampling("regional_elevation_normalization", world.id);
            Candidate candidate{.source = std::move(source), .grid = std::make_unique<ObservationGrid>(),
                                .resolution = resolution,
                                .scaleClass = static_cast<int>(std::lround(100 * std::log2(resolution)))};
            auto& grid = *candidate.grid;
            if (decoded) decoded->sampleLattice(lattice, grid);
            for (int y = 0; !decoded && y < HeightTile::side; ++y) {
                if (stop.stop_requested()) return {};
                for (int x = 0; x < HeightTile::side; ++x) {
                    grid[y * HeightTile::side + x] = local->sample(
                        {lattice.projected[x].x, lattice.projected[y].y},
                        {lattice.geographic[x].longitude, lattice.geographic[y].latitude});
                }
            }
            if (resolution < groundSpacing) {
                // Probe the diagonal midpoint where native samples are
                // finer than the rendered lattice. Spread the probes over
                // the tile to bound the cost of estimating subgrid detail.
                for (int y = 1; y < HeightTile::intervals; y += 4) {
                    if (stop.stop_requested()) return {};
                    for (int x = 1; x < HeightTile::intervals; x += 4) {
                        const auto east = grid[HeightTile::sampleIndex(x + 1, y)];
                        const auto south = grid[HeightTile::sampleIndex(x, y + 1)];
                        if (east.weight < 1 || south.weight < 1 || material(east.height) != material(south.height)) continue;
                        const auto corner = terrainTileSample(world.id, x, y);
                        const Point midpoint{corner.x + projectedSpacing * 0.5, corner.y - projectedSpacing * 0.5};
                        const auto actual = sampleAt(midpoint, toGeographic(midpoint));
                        if (actual.weight < 1 || material(actual.height) != material(east.height)) continue;
                        candidate.subgridError = std::max(candidate.subgridError,
                            std::abs(actual.height - (east.height + south.height) * 0.5F));
                    }
                }
            }
            // A decoded raster has already passed its second identity check.
            if (std::ranges::any_of(grid, [](const auto& sample) { return std::isfinite(sample.height); }) &&
                (decoded || rawIdentity(candidate.source.raster(), stop) == candidate.source.raster().identity)) {
                candidates.push_back(std::move(candidate));
            }
        } catch (const InvalidRegionalRaster&) {
            if (!invalid) invalid = std::current_exception();
        } catch (const std::runtime_error&) {
            if (!error) error = std::current_exception();
        }
    }
    if (!stop.stop_requested() && candidates.empty() && invalid && !error) std::rethrow_exception(invalid);
    const terrain_trace::Scope composition("regional_source_composition", world.id);
    std::ranges::sort(candidates, [](const Candidate& a, const Candidate& b) {
        const auto priorityA = std::pair{a.scaleClass, -static_cast<int>(a.source.provider)};
        const auto priorityB = std::pair{b.scaleClass, -static_cast<int>(b.source.provider)};
        return priorityA != priorityB ? priorityA < priorityB :
            std::tie(a.source.raster().datum, a.source.raster().path) < std::tie(b.source.raster().datum, b.source.raster().path);
    });

    if (complete && error) *complete = false;
    auto result = std::make_shared<HeightTile>(world);
    auto& provenance = result->provenance;
    bool approximate{};
    constexpr auto count = HeightTile::side * HeightTile::side;
    std::array<std::uint8_t, count> owners{};
    owners.fill(HeightTile::unknownSource);
    std::uint32_t contributors{};
    for (std::size_t i = 0; i < world.elevations.size(); ++i) {
        if (i % HeightTile::side == 0 && stop.stop_requested()) return {};
        const auto baseDefined = world.elevations[i] != HeightTile::noData;
        if (baseDefined) owners[i] = 0;
        if (world.classification[i] == TerrainSurface::drying) {
            contributors |= 1;
            continue;
        }
        float height = baseDefined ? world.elevations[i] : std::numeric_limits<float>::quiet_NaN();
        auto surface = world.classification[i];
        const Candidate* lower{};
        std::uint32_t support = baseDefined ? 1 : 0;
        for (auto layer = candidates.end(); layer != candidates.begin();) {
            const auto last = layer--;
            while (layer != candidates.begin() && sameLayer(*(layer - 1), *layer)) --layer;
            float weight{}, sum{}, most{};
            const Candidate* first{};
            TerrainSurface chosen = TerrainSurface::unknown;
            std::uint32_t layerSources{};
            for (auto source = layer; source != last; ++source) {
                const auto sample = (*source->grid)[i];
                const auto sampleMaterial = material(sample.height);
                if (sampleMaterial == TerrainSurface::unknown ||
                    (source->source.raster().landOnly && surface != TerrainSurface::land) ||
                    (chosen != TerrainSurface::unknown && sampleMaterial != chosen)) continue;
                const auto contribution = std::min(sample.weight, 1.0F - weight);
                if (!first || contribution > most) {
                    first = &*source;
                    chosen = sampleMaterial;
                    most = contribution;
                }
                if (contribution > 0) {
                    const auto index = static_cast<unsigned>(&*source - candidates.data()) + 1;
                    layerSources |= std::uint32_t{1} << index;
                }
                weight += contribution;
                sum += sample.height * contribution;
                if (weight >= 1.0F) break;
            }
            if (!first || (weight <= 0 && std::isfinite(height))) continue;
            const auto index = static_cast<std::uint8_t>(first - candidates.data() + 1);
            const auto observation = weight > 0 ? sum / weight : (*first->grid)[i].height;
            const auto alpha = std::clamp(weight, 0.0F, 1.0F);
            if (!std::isfinite(height)) {
                height = observation;
                surface = chosen;
                support = layerSources | (std::uint32_t{1} << index);
                owners[i] = index;
            } else if (surface != chosen) {
                // Keep the break between materials when the observations
                // disagree about which surface occupies this coordinate.
                if (alpha < 0.5F) continue;
                height = observation;
                surface = chosen;
                support = layerSources;
                owners[i] = index;
            } else {
                const bool compatible = !lower || compatibleVisualDatum(*first, *lower, surface);
                if (!compatible && alpha < 1.0F) {
                    // Route the visual transition through worldwide terrain
                    // instead of directly mixing two incompatible datums.
                    if (baseDefined && world.classification[i] == surface) {
                        const auto bridge = static_cast<float>(world.elevations[i]);
                        approximate = true;
                        if (alpha < 0.5F) {
                            height = std::lerp(height, bridge, alpha * 2);
                            support |= 1;
                            if (alpha >= 0.25F) owners[i] = 0;
                            continue;
                        }
                        height = std::lerp(bridge, observation, alpha * 2 - 1);
                        support = alpha > 0.5F ? layerSources | 1 : 1;
                        owners[i] = alpha >= 0.75F ? index : 0;
                    } else {
                        if (alpha < 0.5F) continue;
                        height = observation;
                        support = layerSources;
                        owners[i] = index;
                    }
                } else {
                    height = std::lerp(height, observation, alpha);
                    if (alpha >= 0.5F) owners[i] = index;
                    support = alpha >= 1.0F ? layerSources : support | layerSources;
                    approximate |= alpha < 1.0F && (!lower || first->source.raster().datum != lower->source.raster().datum);
                }
            }
            lower = first;
        }
        contributors |= support;
        if (std::isfinite(height)) {
            const auto elevation = static_cast<std::int16_t>(std::lround(height));
            result->elevations[i] = surface == TerrainSurface::land ? std::max<std::int16_t>(1, elevation) : elevation;
            result->classification[i] = surface;
        }
    }
    if (result->elevations == world.elevations && result->classification == world.classification) {
        if (error && !stop.stop_requested()) std::rethrow_exception(error);
        return {};
    }

    result->maximumError = terrainGeometricError(*result);
    std::unique_lock<std::mutex> nameLock;
    std::optional<NameScope> scope;
    if (vocabulary) {
        nameLock = std::unique_lock(vocabulary->mutex);
        scope.emplace(vocabulary->names);
    }
    std::set<ReliefProvider> providers;
    std::set<std::string> datums;
    std::array<std::uint8_t, maxCandidates + 1> mapped{};
    mapped.fill(HeightTile::unknownSource);
    result->contributions.clear();
    result->sampleSources.clear();
    const auto addContribution = [&](std::size_t index, TerrainSourceContribution entry) {
        mapped[index] = static_cast<std::uint8_t>(result->contributions.size());
        result->contributions.push_back(std::move(entry));
    };
    const auto fallback = (contributors & 1) != 0;
    if (fallback) {
        auto base = world.contributions.empty() ? TerrainSourceContribution{
            .source = world.provenance.source, .generation = world.provenance.version,
            .datum = world.provenance.datum, .nativeResolutionMetres = world.provenance.resolutionMetres,
            .uncertaintyMetres = world.provenance.uncertaintyMetres, .datumStatus = world.provenance.datumStatus
        } : world.contributions.front();
        base.sampleCount = 0;
        addContribution(0, std::move(base));
    } else {
        provenance.source.clear();
        provenance.version.clear();
        provenance.resolutionMetres = -1.0F;
    }
    auto sourceName = provenance.source.text();
    auto version = provenance.version.text();
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const auto index = i + 1;
        if ((contributors & (std::uint32_t{1} << index)) == 0) continue;
        const auto& candidate = candidates[i];
        result->maximumError = std::max(result->maximumError, candidate.subgridError);
        const auto provider = candidate.source.provider;
        if (providers.insert(provider).second) {
            if (!sourceName.empty()) sourceName += " / ";
            sourceName += reliefProviderInfo(provider).name;
            if (!version.empty()) version += " / ";
            version += reliefProviderInfo(provider).version;
        }
        if (provider == ReliefProvider::copernicus30) result->landRefinement = TerrainLandRefinement::copernicus30;
        if (provider == ReliefProvider::copernicus90 && result->landRefinement == TerrainLandRefinement::none) {
            result->landRefinement = TerrainLandRefinement::copernicus90;
        }
        datums.insert(candidate.source.raster().datum.id);
        provenance.resolutionMetres = provenance.resolutionMetres < 0 ? candidate.resolution :
                                      std::min(provenance.resolutionMetres, candidate.resolution);
        Xxh64 sourceId;
        addText(sourceId, relief_detail::rasterLocation(candidate.source.raster().path));
        addText(sourceId, candidate.source.raster().identity);
        addContribution(index, {
            .source = candidate.source.raster().source,
            .generation = sourceId.value(),
            .datum = candidate.source.raster().datum.id,
            .nativeResolutionMetres = candidate.resolution,
            .datumStatus = TerrainDatumStatus::native,
        });
    }
    provenance.source = sourceName;
    provenance.version = version;
    const bool native = !approximate && !fallback && datums.size() == 1;
    provenance.datum = native ? *datums.begin() : std::string(visualDatum);
    scope.reset();
    if (nameLock) nameLock.unlock();
    // Remap in place and allocate only when the implicit attribution
    // would lose information, including unowned observations.
    bool implicit = true;
    for (std::size_t i = 0; i < owners.size(); ++i) {
        auto& id = owners[i];
        if (id != HeightTile::unknownSource) id = mapped[id];
        if (id != HeightTile::unknownSource) ++result->contributions[id].sampleCount;
        if (result->sampleSource(i) != id) implicit = false;
    }
    if (!implicit) result->sampleSources.assign(owners.begin(), owners.end());
    provenance.effectiveResolutionMetres = std::max(provenance.resolutionMetres, static_cast<float>(groundSpacing));
    provenance.uncertaintyMetres = -1.0F;
    provenance.datumStatus = native ? TerrainDatumStatus::native : TerrainDatumStatus::approximate;
    return result;
}

std::shared_ptr<const HeightTile> composeRegionalTerrain(const HeightTile& world, const RegionalReliefInputs& inputs,
                                                        std::stop_token stop, bool* complete,
                                                        RegionalTerrainNames* vocabulary) {
    return composeWithReaders(world, inputs, stop, complete, vocabulary, nullptr);
}

struct PackTerrainComposer::Impl {
    explicit Impl(std::size_t maximumRasterBytes) : rasters(maximumRasterBytes) {}
    PackRasters rasters;
    RegionalTerrainNames names;
};

PackTerrainComposer::PackTerrainComposer(std::size_t maximumRasterBytes)
    : impl_(std::make_unique<Impl>(maximumRasterBytes)) {}
PackTerrainComposer::~PackTerrainComposer() = default;

std::shared_ptr<const HeightTile> PackTerrainComposer::compose(const HeightTile& world,
                                                              const RegionalReliefInputs& inputs, bool& complete) {
    return composeWithReaders(world, inputs, {}, &complete, &impl_->names, &impl_->rasters);
}

} // namespace chart
