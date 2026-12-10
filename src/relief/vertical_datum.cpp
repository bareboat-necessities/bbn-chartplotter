/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vertical_datum.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/gdal_registration.hpp"
#include "util/xxhash64.hpp"

#include <cpl_json.h>
#include <gdal_priv.h>
#include <ogr_spatialref.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace chart {
namespace {

// S-57 Edition 3.1, Appendix A, attribute VERDAT.
constexpr std::array<const char*, 31> verdatNames{
    nullptr, "MLWS", "MLLWS", "MSL", "LLW", "MLW", "LLWS", "AMLWS", "ISLW", "LWS", "ALAT", "NLLW", "MLLW", "LW",
    "AMLW", "AMLLW", "MHW", "MHWS", "HW", "AMSL", "HWS", "MHHW", "ESLW", "LAT", "local datum", "IGLD 1985", "MWL",
    "LLWLT", "HHWLT", "NHHW", "HAT"};
// VERDAT 24, "local datum", names no reproducible surface.
constexpr long localDatum = 24;

constexpr float noValue = std::numeric_limits<float>::quiet_NaN();

struct GridGeometry {
    std::array<double, 4> bounds;
    int columns;
    int rows;
    bool operator==(const GridGeometry&) const = default;
};

struct GridRaster {
    GridGeometry geometry;
    std::vector<float> samples;
};

GridRaster loadGridRaster(const std::filesystem::path& file, const std::shared_ptr<ResourceManager>& resources,
                          ResourceReservation& retained, std::size_t retainedBytesPerNode,
                          const std::optional<GridGeometry>& alignment) {
    if (!std::filesystem::is_regular_file(file)) throw std::runtime_error("Missing local datum grid " + file.string());
    const char* const drivers[]{"GTiff", nullptr};
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> raster(
        static_cast<GDALDataset*>(GDALOpenEx(file.c_str(), GDAL_OF_RASTER, drivers, nullptr, nullptr)), GDALClose);
    if (!raster) throw std::runtime_error("Cannot open datum grid " + file.string());
    const auto reject = [&](std::string_view reason) {
        return std::runtime_error("Datum grid " + file.string() + " " + std::string(reason));
    };
    const auto* source = raster->GetSpatialRef();
    const auto columns = raster->GetRasterXSize(), rows = raster->GetRasterYSize();
    OGRSpatialReference wgs84;
    wgs84.SetWellKnownGeogCS("WGS84");
    std::array<double, 6> transform{};
    if (!source || !source->IsGeographic() || !source->IsSameGeogCS(&wgs84) ||
        raster->GetGeoTransform(transform.data()) != CE_None || transform[2] != 0 || transform[4] != 0 ||
        !(transform[1] > 0) || !(transform[5] < 0) || columns < 2 || rows < 2 || columns > 4096 || rows > 4096 ||
        raster->GetRasterCount() != 1) {
        throw reject("must be a single-band north-up WGS 84 raster with 2–4096 samples per side");
    }
    auto* band = raster->GetRasterBand(1);
    const std::string_view units(band->GetUnitType());
    if ((!units.empty() && units != "m" && units != "metre" && units != "meter") ||
        band->GetScale() != 1 || band->GetOffset() != 0) {
        throw reject("must contain unscaled values in metres");
    }
    const GridGeometry geometry{{transform[0] + 0.5 * transform[1], transform[3] + (rows - 0.5) * transform[5],
                                 transform[0] + (columns - 0.5) * transform[1], transform[3] + 0.5 * transform[5]},
                                columns, rows};
    if (alignment && geometry != *alignment) throw reject("must share the same sampling grid");
    const auto nodes = static_cast<std::size_t>(columns) * rows;
    if (!retained.tryGrow(nodes * retainedBytesPerNode, Priority::visibleRelief)) {
        throw ResourcePressure("Resource budget cannot hold the datum samples in " + file.string());
    }
    const auto hasMask = (band->GetMaskFlags() & GMF_ALL_VALID) == 0;
    const auto maskRows = std::min(rows, 64 * 1024 / columns);
    const auto maskBytes = hasMask ? static_cast<std::size_t>(columns) * maskRows : 0;
    ResourceReservation decode;
    if (resources) {
        int blockWidth{}, blockHeight{};
        band->GetBlockSize(&blockWidth, &blockHeight);
        const auto nativeSampleBytes = GDALGetDataTypeSizeBytes(band->GetRasterDataType()) + (hasMask ? 1 : 0);
        if (blockWidth <= 0 || blockHeight <= 0 || nativeSampleBytes <= 0 ||
            static_cast<std::size_t>(blockWidth) > (std::numeric_limits<std::size_t>::max() - maskBytes) /
                static_cast<std::size_t>(blockHeight) / static_cast<std::size_t>(nativeSampleBytes)) {
            throw reject("has an invalid raster block size");
        }
        const auto decodeBytes = static_cast<std::size_t>(blockWidth) * blockHeight * nativeSampleBytes + maskBytes;
        auto allowed = resources->tryReserve(ResourceKind::decompression, decodeBytes, Priority::visibleRelief);
        if (!allowed) throw ResourcePressure("Resource budget cannot decode datum grid " + file.string());
        decode = std::move(*allowed);
    }
    GridRaster result{geometry, std::vector<float>(nodes)};
    if (band->RasterIO(GF_Read, 0, 0, columns, rows, result.samples.data(), columns, rows, GDT_Float32,
                       0, 0, nullptr) != CE_None) {
        throw reject("could not be read");
    }
    if (hasMask) {
        std::vector<std::uint8_t> mask(maskBytes);
        auto* maskBand = band->GetMaskBand();
        if (!maskBand) throw reject("could not read its coverage mask");
        for (int row = 0; row < rows; row += maskRows) {
            const int count = std::min(rows - row, maskRows);
            if (maskBand->RasterIO(GF_Read, 0, row, columns, count, mask.data(), columns, count,
                                   GDT_Byte, 0, 0, nullptr) != CE_None) {
                throw reject("could not read its coverage mask");
            }
            const auto begin = static_cast<std::size_t>(row) * columns;
            for (std::size_t i = 0; i < static_cast<std::size_t>(columns) * count; ++i) {
                if (!mask[i]) result.samples[begin + i] = noValue;
            }
        }
    }
    for (auto& value : result.samples) if (!std::isfinite(value)) value = noValue;
    return result;
}

} // namespace

VerticalDatum VerticalDatum::unknown(std::string_view source) {
    return {"unknown:" + std::string(source)};
}

VerticalDatum VerticalDatum::s57(long verdat, std::string_view source) {
    if (verdat < 1 || verdat >= static_cast<long>(verdatNames.size()) || verdat == localDatum) {
        return unknown(source);
    }
    return {"S57:" + std::to_string(verdat)};
}

VerticalDatum VerticalDatum::ellipsoidal(std::string_view realization) {
    return realization.empty() ? unknown("unnamed-ellipsoid") : VerticalDatum{"ellipsoid:" + std::string(realization)};
}

VerticalDatum VerticalDatum::regional(std::string_view identifier) {
    return identifier.empty() ? unknown("unnamed-region") : VerticalDatum{"regional:" + std::string(identifier)};
}

VerticalDatum VerticalDatum::local(std::string_view identifier) {
    return identifier.empty() ? unknown("unnamed-local-datum") : VerticalDatum{"local:" + std::string(identifier)};
}

bool VerticalDatum::known() const {
    return !id.empty() && !id.starts_with("unknown");
}

std::string VerticalDatum::name() const {
    if (id == "NAVD88") return "NAVD 88";
    if (id == "EGM96" || id == "EGM2008") return id;
    if (id.starts_with("ellipsoid:")) return id.substr(10) + " ellipsoid";
    if (id.starts_with("regional:")) return id.substr(9);
    if (id.starts_with("local:")) return id.substr(6);
    if (id.starts_with("S57:")) {
        long code{};
        const auto text = std::string_view(id).substr(4);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), code);
        if (parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() &&
            code > 0 && code < static_cast<long>(verdatNames.size())) {
            return verdatNames[static_cast<std::size_t>(code)];
        }
    }
    return known() ? id : "unknown datum";
}

namespace datum_detail {

DatumTransformResult failure(DatumAvailability availability, std::string detail) {
    DatumTransformResult result;
    result.availability = availability;
    result.detail = std::move(detail);
    return result;
}

std::optional<DatumTransformResult> initialResult(const DatumTransformRequest& request) {
    if (request.stop.stop_requested()) return failure(DatumAvailability::cancelled, "Transformation cancelled");
    const auto validEpoch = [](const std::optional<double>& epoch) {
        return !epoch || (std::isfinite(*epoch) && *epoch > 0);
    };
    if (!std::isfinite(request.longitude) || !std::isfinite(request.latitude) ||
        request.latitude < -90 || request.latitude > 90 || request.horizontalFrame.empty() ||
        !validEpoch(request.sourceEpoch) || !validEpoch(request.destinationEpoch) ||
        (request.maximumUncertainty && (!std::isfinite(*request.maximumUncertainty) || *request.maximumUncertainty < 0))) {
        return failure(DatumAvailability::invalidRequest, "Invalid coordinates, horizontal frame, epoch or uncertainty");
    }
    if (!request.source.known() || !request.destination.known()) {
        return failure(DatumAvailability::unknownDatum, "A vertical datum has no documented reference surface");
    }
    if (request.source != request.destination || request.sourceEpoch != request.destinationEpoch) return std::nullopt;
    DatumTransformResult result;
    result.availability = DatumAvailability::available;
    result.separation = DatumSeparation{0, 0, false};
    result.provider = "identity";
    result.sourceEpoch = request.sourceEpoch;
    result.destinationEpoch = request.destinationEpoch;
    result.provenance = request.source.id;
    return result;
}

DatumTransformResult checkResult(const DatumTransformRequest& request, DatumTransformResult result) {
    if (request.stop.stop_requested()) return failure(DatumAvailability::cancelled, "Transformation cancelled");
    if (result.availability != DatumAvailability::available) {
        result.separation.reset();
        return result;
    }
    if (!result.separation || !std::isfinite(result.separation->meters) ||
        result.separation->uncertainty < 0 || std::isinf(result.separation->uncertainty)) {
        return failure(DatumAvailability::providerError, "The provider returned an invalid separation");
    }
    const auto& separation = *result.separation;
    if (separation.continued && !request.allowContinued) {
        result.availability = DatumAvailability::outsideCoverage;
        result.detail = "This location requires continuation beyond the source model";
    } else if ((request.sourceEpoch && request.sourceEpoch != result.sourceEpoch) ||
               (request.destinationEpoch && request.destinationEpoch != result.destinationEpoch)) {
        result.availability = DatumAvailability::incompatibleEpoch;
        result.detail = "The model does not support the requested reference epochs";
    } else if (request.maximumUncertainty &&
               (!std::isfinite(separation.uncertainty) || separation.uncertainty > *request.maximumUncertainty)) {
        result.availability = DatumAvailability::accuracyUnavailable;
        result.detail = "The model does not establish the required uncertainty";
    } else if (request.permitsLicense && !request.permitsLicense(result.license)) {
        result.availability = DatumAvailability::licenseRestricted;
        result.detail = "The transformation model's license is outside the request policy";
    }
    if (!result.available()) result.separation.reset();
    return result;
}

} // namespace datum_detail

VerticalDatumService::VerticalDatumService(std::vector<std::shared_ptr<const VerticalDatumProvider>> providers)
    : providers_(std::move(providers)) {
    if (std::ranges::any_of(providers_, [](const auto& provider) { return !provider; })) {
        throw std::invalid_argument("A vertical datum provider cannot be null");
    }
    std::ranges::stable_sort(providers_, {}, [](const auto& provider) { return provider->tier(); });
}

DatumTransformResult VerticalDatumService::transform(const DatumTransformRequest& request) const {
    if (auto result = datum_detail::initialResult(request)) return std::move(*result);
    auto failure = datum_detail::failure(DatumAvailability::unsupportedPair, "No configured provider serves this datum pair");
    const auto tryProvider = [&](const auto& provider, const DatumTransformRequest& query) {
        try {
            return datum_detail::checkResult(query, provider->transform(query));
        } catch (const std::exception& error) {
            return datum_detail::checkResult(query, datum_detail::failure(DatumAvailability::providerError, error.what()));
        }
    };
    const auto rememberFailure = [&](DatumTransformResult result) {
        if (failure.availability == DatumAvailability::unsupportedPair ||
            result.availability == DatumAvailability::providerError ||
            (failure.availability == DatumAvailability::offlineMiss && result.availability != DatumAvailability::unsupportedPair)) {
            failure = std::move(result);
        }
    };
    auto local = request;
    local.allowNetwork = false;
    for (const auto& provider : providers_) {
        auto result = tryProvider(provider, local);
        if (result.available() || result.availability == DatumAvailability::cancelled) return result;
        rememberFailure(std::move(result));
    }
    if (request.allowNetwork) {
        for (const auto& provider : providers_) {
            if (provider->tier() != DatumProviderTier::online) continue;
            auto result = tryProvider(provider, request);
            if (result.available() || result.availability == DatumAvailability::cancelled) return result;
            rememberFailure(std::move(result));
        }
    }
    return failure;
}

struct VerticalDatumModel::Grid {
    struct Surface {
        VerticalDatum datum;
        std::vector<float> zero;
        std::vector<float> uncertainty;
        std::vector<std::uint8_t> continued;
        bool complete;
    };

    struct Zero {
        double height;
        double uncertainty;
        bool continued;
        bool interpolated{};
    };

    ResourceReservation reservation;
    std::string name;
    VerticalDatum pivot;
    double west{}, south{}, east{}, north{};
    int columns{}, rows{};
    double stepX{}, stepY{};
    std::vector<Surface> surfaces;
    std::string identity;
    std::string provider, modelVersion, modelEpoch, provenance, license, horizontalFrame;
    std::optional<double> referenceEpoch;
    DatumInterpolation nodeInterpolation;

    static ResourceReservation reserve(const SeparationGrid& grid, std::size_t surfaceCount,
                                       const std::shared_ptr<ResourceManager>& resources) {
        if (!resources) return {};
        auto bytes = sizeof(Grid) + surfaceCount * sizeof(Surface) + grid.name.capacity() + grid.pivot.id.capacity() +
                     grid.provider.capacity() + grid.modelVersion.capacity() + grid.modelEpoch.capacity() +
                     grid.provenance.capacity() + grid.license.capacity() + grid.horizontalFrame.capacity();
        const auto nodes = static_cast<std::size_t>(std::clamp(grid.columns, 0, 4096)) *
                           std::clamp(grid.rows, 0, 4096);
        for (const auto& source : grid.surfaces) {
            bytes += (source.zero.capacity() + source.uncertainty.capacity()) * sizeof(float) +
                     std::max(nodes, source.continued.capacity()) + source.datum.id.capacity();
        }
        auto charge = resources->tryReserve(ResourceKind::datum, bytes, Priority::visibleRelief);
        if (!charge) throw ResourcePressure("Resource budget cannot hold datum grid " + grid.name);
        return std::move(*charge);
    }

    explicit Grid(SeparationGrid grid, const std::shared_ptr<ResourceManager>& resources,
                  ResourceReservation admitted = {})
        : reservation(admitted.bytes() ? std::move(admitted) : reserve(grid, grid.surfaces.size(), resources)),
          name(std::move(grid.name)), pivot(std::move(grid.pivot)), west(grid.west), south(grid.south),
          east(grid.east), north(grid.north), columns(grid.columns), rows(grid.rows), provider(std::move(grid.provider)),
          modelVersion(std::move(grid.modelVersion)), modelEpoch(std::move(grid.modelEpoch)),
          provenance(std::move(grid.provenance)), license(std::move(grid.license)),
          horizontalFrame(std::move(grid.horizontalFrame)), referenceEpoch(grid.referenceEpoch),
          nodeInterpolation(grid.nodeInterpolation) {
        const auto invalid = [&](const std::string& what) {
            return std::invalid_argument("Vertical datum grid " + name + ": " + what);
        };
        if (name.empty()) throw std::invalid_argument("Vertical datum grid without a name");
        if (!pivot.known()) throw invalid("unknown pivot datum");
        if (!(west < east) || !(south < north) || west < -180 || east > 180 || south < -90 || north > 90 ||
            columns < 2 || rows < 2 || columns > 4096 || rows > 4096) {
            throw invalid("invalid extent");
        }
        if (grid.surfaces.empty()) throw invalid("no surfaces");
        if (horizontalFrame.empty() || (referenceEpoch && (!std::isfinite(*referenceEpoch) || *referenceEpoch <= 0))) {
            throw invalid("invalid reference frame or epoch");
        }
        stepX = (east - west) / (columns - 1);
        stepY = (north - south) / (rows - 1);
        const auto nodes = static_cast<std::size_t>(columns) * rows;
        surfaces.reserve(grid.surfaces.size());
        Xxh64 digest;
        const auto hash = [&](const auto& value) { digest.add(&value, sizeof value); };
        const auto hashText = [&](const std::string& text) { digest.add(text.data(), text.size() + 1); };
        hashText(pivot.id);
        for (const auto* text : {&provenance, &provider, &modelVersion, &modelEpoch, &license, &horizontalFrame}) {
            hashText(*text);
        }
        hash(referenceEpoch.value_or(0));
        hash(nodeInterpolation);
        for (const double edge : {west, south, east, north}) hash(edge);
        hash(columns);
        hash(rows);
        for (auto& source : grid.surfaces) {
            if (!source.datum.known() || holds(source.datum)) throw invalid("unknown or repeated datum");
            if (source.continued.empty()) source.continued.assign(nodes, 0);
            if (source.zero.size() != nodes || source.uncertainty.size() != nodes || source.continued.size() != nodes) {
                throw invalid("wrong number of nodes");
            }
            for (std::size_t i = 0; i < nodes; ++i) {
                const auto zero = source.zero[i], spread = source.uncertainty[i];
                if (std::abs(zero) > 100 || spread < 0 || spread > 100) throw invalid("implausible node");
            }
            hashText(source.datum.id);
            digest.add(source.zero.data(), nodes * sizeof(float));
            digest.add(source.uncertainty.data(), nodes * sizeof(float));
            digest.add(source.continued.data(), nodes);
            const auto complete = std::ranges::all_of(source.zero, [](float value) { return std::isfinite(value); }) &&
                                  std::ranges::none_of(source.continued, [](auto value) { return value != 0; });
            surfaces.push_back({std::move(source.datum), std::move(source.zero), std::move(source.uncertainty),
                                std::move(source.continued), complete});
        }
        std::ostringstream text;
        text << name << '#' << std::hex << std::setw(16) << std::setfill('0') << digest.value();
        identity = text.str();
    }

    [[nodiscard]] bool contains(double longitude, double latitude) const {
        return longitude >= west && longitude <= east && latitude >= south && latitude <= north;
    }

    [[nodiscard]] bool holds(const VerticalDatum& datum) const {
        return datum == pivot || std::ranges::any_of(surfaces, [&](const auto& s) { return s.datum == datum; });
    }

    [[nodiscard]] bool overlaps(double westEdge, double southEdge, double eastEdge, double northEdge) const {
        return westEdge <= east && eastEdge >= west && southEdge <= north && northEdge >= south;
    }

    [[nodiscard]] bool covers(const VerticalDatum& datum, double westEdge, double southEdge, double eastEdge,
                              double northEdge) const {
        if (!contains(westEdge, southEdge) || !contains(eastEdge, northEdge)) return false;
        if (datum == pivot) return true;
        const auto surface = std::ranges::find(surfaces, datum, &Surface::datum);
        if (surface == surfaces.end()) return false;
        if (surface->complete) return true;
        const auto firstCol = std::clamp(static_cast<int>(std::floor((westEdge - west) / stepX)), 0, columns - 1);
        const auto lastCol = std::clamp(static_cast<int>(std::ceil((eastEdge - west) / stepX)), 0, columns - 1);
        const auto firstRow = std::clamp(static_cast<int>(std::floor((north - northEdge) / stepY)), 0, rows - 1);
        const auto lastRow = std::clamp(static_cast<int>(std::ceil((north - southEdge) / stepY)), 0, rows - 1);
        for (int row = firstRow; row <= lastRow; ++row) {
            for (int col = firstCol; col <= lastCol; ++col) {
                const auto at = static_cast<std::size_t>(row) * columns + col;
                if (!std::isfinite(surface->zero[at]) || surface->continued[at]) return false;
            }
        }
        return true;
    }

    [[nodiscard]] std::optional<Zero> zero(const VerticalDatum& datum, double longitude, double latitude) const {
        if (!contains(longitude, latitude)) return std::nullopt;
        if (datum == pivot) return Zero{0, 0, false};
        const auto found = std::ranges::find(surfaces, datum, &Surface::datum);
        if (found == surfaces.end()) return std::nullopt;
        const double x = std::clamp((longitude - west) / stepX, 0.0, columns - 1.0);
        const double y = std::clamp((north - latitude) / stepY, 0.0, rows - 1.0);
        const int col = std::min(static_cast<int>(x), columns - 2);
        const int row = std::min(static_cast<int>(y), rows - 2);
        const double fx = x - col, fy = y - row;
        const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        const auto index = [&](int c, int r) { return static_cast<std::size_t>(r) * columns + c; };
        const std::array nodes{index(col, row), index(col + 1, row), index(col, row + 1), index(col + 1, row + 1)};
        double height = 0, uncertainty = 0;
        bool continued = false;
        for (std::size_t i = 0; i < nodes.size(); ++i) {
            if (weights[i] <= 0) continue;
            const auto value = found->zero[nodes[i]];
            // Every node that contributes must be defined: no partial weights.
            if (!std::isfinite(value)) return std::nullopt;
            height += weights[i] * value;
            // The largest contributing uncertainty, NaN if any is unstated.
            const auto spread = found->uncertainty[nodes[i]];
            uncertainty = std::isnan(spread) || std::isnan(uncertainty) ? std::numeric_limits<double>::quiet_NaN()
                                                                         : std::max<double>(uncertainty, spread);
            continued |= found->continued[nodes[i]] != 0;
        }
        return Zero{height, uncertainty, continued, (fx > 0 && fx < 1) || (fy > 0 && fy < 1)};
    }
};

VerticalDatumModel::VerticalDatumModel() = default;
VerticalDatumModel::~VerticalDatumModel() = default;
VerticalDatumModel::VerticalDatumModel(const VerticalDatumModel&) = default;
VerticalDatumModel& VerticalDatumModel::operator=(const VerticalDatumModel&) = default;
VerticalDatumModel::VerticalDatumModel(VerticalDatumModel&&) noexcept = default;
VerticalDatumModel& VerticalDatumModel::operator=(VerticalDatumModel&&) noexcept = default;

VerticalDatumModel::VerticalDatumModel(std::vector<SeparationGrid> grids, std::shared_ptr<ResourceManager> resources,
                                       DatumProviderTier tier) : tier_(tier) {
    for (auto& grid : grids) grids_.push_back(std::make_shared<const Grid>(std::move(grid), resources));
    finishGrids();
}

void VerticalDatumModel::finishGrids() {
    // Overlapping grids are consulted in name order, so the answer never
    // depends on the order the grids were supplied in.
    std::ranges::sort(grids_, {}, [](const auto& grid) { return grid->name; });
    for (std::size_t i = 1; i < grids_.size(); ++i) {
        if (grids_[i]->name == grids_[i - 1]->name) {
            throw std::invalid_argument("Repeated vertical datum grid " + grids_[i]->name);
        }
    }
    identify();
}

void VerticalDatumModel::identify() {
    identity_.clear();
    for (const auto& grid : grids_) identity_ += (identity_.empty() ? "" : ";") + grid->identity;
    if (identity_.empty()) identity_ = "none";
}

std::optional<DatumSeparation> VerticalDatumModel::separation(const VerticalDatum& from, const VerticalDatum& to,
                                                              double longitude, double latitude) const {
    if (from == to) return DatumSeparation{0, 0, false};
    if (!from.known() || !to.known() || !std::isfinite(longitude) || !std::isfinite(latitude)) return std::nullopt;
    longitude = std::remainder(longitude, 360.0);
    for (const auto& grid : grids_) {
        const double lon = std::abs(longitude) == 180 && !grid->contains(longitude, latitude) ? -longitude : longitude;
        const auto source = grid->zero(from, lon, latitude);
        if (!source) continue;
        const auto target = grid->zero(to, lon, latitude);
        if (!target) continue;
        // z_pivot = z_from + zero_from = z_to + zero_to.
        return DatumSeparation{source->height - target->height, std::hypot(source->uncertainty, target->uncertainty),
                               source->continued || target->continued};
    }
    return std::nullopt;
}

DatumTransformResult VerticalDatumModel::transform(const DatumTransformRequest& request) const {
    if (auto result = datum_detail::initialResult(request)) return std::move(*result);
    auto failure = datum_detail::failure(DatumAvailability::unsupportedPair, "No grid relates the requested datums");
    const double longitude = std::remainder(request.longitude, 360.0);
    for (const auto& grid : grids_) {
        if (request.stop.stop_requested()) return datum_detail::failure(DatumAvailability::cancelled, "Transformation cancelled");
        if (!grid->holds(request.source) || !grid->holds(request.destination)) continue;
        const double lon = std::abs(longitude) == 180 && !grid->contains(longitude, request.latitude) ? -longitude : longitude;
        DatumTransformResult result;
        result.provider = grid->provider;
        result.modelVersion = grid->modelVersion;
        result.modelEpoch = grid->modelEpoch;
        result.provenance = grid->provenance.empty() ? grid->name : grid->provenance;
        result.license = grid->license;
        result.coverage = DatumArea{grid->west, grid->south, grid->east, grid->north};
        const auto canonicalFrame = [](std::string_view frame) { return frame == "EPSG:4326" ? "WGS84" : frame; };
        if (canonicalFrame(request.horizontalFrame) != canonicalFrame(grid->horizontalFrame)) {
            result.availability = DatumAvailability::incompatibleFrame;
            result.detail = "The grid requires " + grid->horizontalFrame + " geographic coordinates";
            failure = std::move(result);
            continue;
        }
        const auto source = grid->zero(request.source, lon, request.latitude);
        const auto target = grid->zero(request.destination, lon, request.latitude);
        if (!source || !target) {
            result.availability = DatumAvailability::outsideCoverage;
            result.detail = "The grid has no complete sample at this location";
            failure = std::move(result);
            continue;
        }
        // z_pivot = z_source + zero_source = z_destination + zero_destination.
        const bool continued = source->continued || target->continued;
        result.availability = DatumAvailability::available;
        result.separation = DatumSeparation{source->height - target->height,
            std::hypot(source->uncertainty, target->uncertainty), continued};
        result.sourceEpoch = grid->referenceEpoch;
        result.destinationEpoch = grid->referenceEpoch;
        result.interpolation = continued ? DatumInterpolation::continued :
            (source->interpolated || target->interpolated ? DatumInterpolation::bilinear : grid->nodeInterpolation);
        result = datum_detail::checkResult(request, std::move(result));
        if (result.available()) return result;
        failure = std::move(result);
    }
    return failure;
}

bool VerticalDatumModel::relates(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                                 double east, double north) const {
    if (from == to) return true;
    if (!from.known() || !to.known()) return false;
    return std::ranges::any_of(grids_, [&](const auto& grid) {
        return grid->holds(from) && grid->holds(to) && grid->overlaps(west, south, east, north);
    });
}

bool VerticalDatumModel::covers(const VerticalDatum& from, const VerticalDatum& to, double west, double south,
                                double east, double north) const {
    if (from == to) return true;
    if (!from.known() || !to.known() || !(west <= east && south <= north)) return false;
    return std::ranges::any_of(grids_, [&](const auto& grid) {
        return grid->covers(from, west, south, east, north) && grid->covers(to, west, south, east, north);
    });
}

std::optional<VerticalDatum> VerticalDatumModel::commonFrame(std::span<const VerticalDatum> sources,
                                                             DatumArea area) const {
    if (sources.empty() || !std::ranges::all_of(sources, &VerticalDatum::known) ||
        !(area.west <= area.east && area.south <= area.north && area.south >= -90 && area.north <= 90) ||
        !(area.east - area.west <= 360) || area.west < -360 || area.east > 360) return std::nullopt;
    // A geodetic output makes the choice independent of the available chart
    // datums, so successive cells can add coverage without changing it.
    const auto usable = [&](const VerticalDatum& candidate) {
        return std::ranges::all_of(sources, [&](const VerticalDatum& source) {
            if (area.west < -180) {
                return covers(source, candidate, -180, area.south, area.east, area.north) &&
                    covers(source, candidate, area.west + 360, area.south, 180, area.north);
            }
            if (area.east > 180) {
                return covers(source, candidate, area.west, area.south, 180, area.north) &&
                    covers(source, candidate, -180, area.south, area.east - 360, area.north);
            }
            return covers(source, candidate, area.west, area.south, area.east, area.north);
        });
    };
    for (const auto& geodetic : {VerticalDatum::egm2008(), VerticalDatum::navd88(), VerticalDatum::egm96()}) {
        if (usable(geodetic)) return geodetic;
    }
    std::vector<VerticalDatum> candidates;
    for (const auto& grid : grids_) {
        if (!grid->overlaps(area.west, area.south, area.east, area.north)) continue;
        candidates.push_back(grid->pivot);
        for (const auto& surface : grid->surfaces) candidates.push_back(surface.datum);
    }
    std::ranges::sort(candidates);
    const auto repeated = std::ranges::unique(candidates);
    const auto found = std::find_if(candidates.begin(), repeated.begin(), usable);
    return found == repeated.begin() ? std::nullopt : std::optional{*found};
}

VerticalDatumModel VerticalDatumModel::subset(double west, double south, double east, double north) const {
    VerticalDatumModel result;
    result.tier_ = tier_;
    for (const auto& grid : grids_) {
        if (grid->overlaps(west, south, east, north) ||
            (west < -180 && grid->overlaps(west + 360, south, 180, north)) ||
            (east > 180 && grid->overlaps(-180, south, east - 360, north))) result.grids_.push_back(grid);
    }
    result.identify();
    return result;
}

VerticalDatumModel VerticalDatumModel::withFallback(const VerticalDatumModel& fallback) const {
    auto result = *this;
    result.grids_.insert(result.grids_.end(), fallback.grids_.begin(), fallback.grids_.end());
    result.identify();
    return result;
}

std::shared_ptr<const VerticalDatumModel> loadLocalDatumGrids(const std::filesystem::path& manifest,
                                                             std::shared_ptr<ResourceManager> resources) {
    registerGdalDrivers();
    CPLJSONDocument document;
    if (!std::filesystem::is_regular_file(manifest) || !document.Load(manifest.string())) {
        throw std::runtime_error("Cannot read datum-grid manifest " + manifest.string());
    }
    const auto grids = document.GetRoot().GetArray("grids");
    if (grids.Size() == 0) throw std::runtime_error("No vertical datum grids in " + manifest.string());
    auto result = std::make_shared<VerticalDatumModel>();
    for (const auto& entry : grids) {
        const auto text = [&](const char* key) {
            const auto property = entry.GetObj(key);
            const auto value = property.ToString();
            if (property.GetType() != CPLJSONObject::Type::String || value.empty()) {
                throw std::runtime_error(std::string("Datum grid requires ") + key);
            }
            return value;
        };
        SeparationGrid grid;
        grid.name = "local:" + text("name");
        grid.pivot = {text("pivot")};
        grid.provider = text("provider");
        grid.modelVersion = text("version");
        grid.modelEpoch = text("epoch");
        grid.provenance = grid.provider + '/' + grid.modelVersion + '/' + grid.modelEpoch;
        grid.license = entry.GetString("license");
        if (const auto referenceEpoch = entry.GetObj("reference_epoch"); referenceEpoch.IsValid()) {
            const auto type = referenceEpoch.GetType();
            if (type != CPLJSONObject::Type::Double && type != CPLJSONObject::Type::Integer &&
                type != CPLJSONObject::Type::Long) throw std::runtime_error("Datum grid reference_epoch must be numeric");
            grid.referenceEpoch = referenceEpoch.ToDouble();
        }
        if (text("units") != "m" || text("positive") != "up") {
            throw std::runtime_error("Datum grid samples must be metres positive up in the stated pivot");
        }
        const auto surfaces = entry.GetArray("surfaces");
        auto retained = VerticalDatumModel::Grid::reserve(grid, surfaces.Size(), resources);
        std::optional<GridGeometry> alignment;
        for (const auto& surface : surfaces) {
            const auto raster = surface.GetString("file");
            auto datum = surface.GetString("datum");
            if (raster.empty() || datum.empty()) throw std::runtime_error("Datum grid surface requires file and datum");
            if (!retained.tryGrow(datum.capacity(), Priority::visibleRelief)) {
                throw ResourcePressure("Resource budget cannot hold datum grid " + grid.name);
            }
            // The surface, its uncertainty and the model's continuation flags all remain resident.
            constexpr auto retainedBytesPerNode = 2 * sizeof(float) + sizeof(std::uint8_t);
            auto values = loadGridRaster(manifest.parent_path() / raster, resources, retained,
                                         retainedBytesPerNode, alignment);
            alignment = values.geometry;
            std::vector<float> uncertainty;
            if (const auto spread = surface.GetString("uncertainty_file"); !spread.empty()) {
                auto source = loadGridRaster(manifest.parent_path() / spread, resources, retained, 0, alignment);
                uncertainty = std::move(source.samples);
            } else {
                const auto spreadMetres = surface.GetDouble("uncertainty_m", noValue);
                uncertainty.assign(values.samples.size(), static_cast<float>(spreadMetres));
            }
            grid.surfaces.push_back({VerticalDatum{std::move(datum)}, std::move(values.samples), std::move(uncertainty), {}});
        }
        if (alignment) {
            grid.west = alignment->bounds[0];
            grid.south = alignment->bounds[1];
            grid.east = alignment->bounds[2];
            grid.north = alignment->bounds[3];
            grid.columns = alignment->columns;
            grid.rows = alignment->rows;
        }
        result->grids_.push_back(std::make_shared<const VerticalDatumModel::Grid>(
            std::move(grid), resources, std::move(retained)));
    }
    result->finishGrids();
    return result;
}

} // namespace chart
