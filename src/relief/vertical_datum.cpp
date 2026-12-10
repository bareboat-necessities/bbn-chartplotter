/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vertical_datum.hpp"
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

struct GridRaster {
    std::array<double, 4> bounds;
    int columns;
    int rows;
    std::vector<float> samples;
};

GridRaster loadGridRaster(const std::filesystem::path& file) {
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
    GridRaster result{{transform[0] + 0.5 * transform[1], transform[3] + (rows - 0.5) * transform[5],
                       transform[0] + (columns - 0.5) * transform[1], transform[3] + 0.5 * transform[5]},
                      columns, rows, std::vector<float>(static_cast<std::size_t>(columns) * rows)};
    if (band->RasterIO(GF_Read, 0, 0, columns, rows, result.samples.data(), columns, rows, GDT_Float32,
                       0, 0, nullptr) != CE_None) {
        throw reject("could not be read");
    }
    if ((band->GetMaskFlags() & GMF_ALL_VALID) == 0) {
        std::vector<std::uint8_t> mask(result.samples.size());
        auto* maskBand = band->GetMaskBand();
        if (!maskBand || maskBand->RasterIO(GF_Read, 0, 0, columns, rows, mask.data(), columns, rows,
                                            GDT_Byte, 0, 0, nullptr) != CE_None) {
            throw reject("could not read its coverage mask");
        }
        for (std::size_t i = 0; i < result.samples.size(); ++i) {
            if (!mask[i]) result.samples[i] = noValue;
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

bool VerticalDatum::known() const {
    return !id.empty() && !id.starts_with("unknown");
}

std::string VerticalDatum::name() const {
    if (id == "NAVD88") return "NAVD 88";
    if (id == "EGM2008") return "EGM2008";
    if (id.starts_with("S57:")) {
        long code{};
        const auto text = std::string_view(id).substr(4);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), code);
        if (parsed.ec == std::errc{} && code > 0 && code < static_cast<long>(verdatNames.size())) {
            return verdatNames[static_cast<std::size_t>(code)];
        }
    }
    return "unknown datum";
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
    };

    std::string name;
    VerticalDatum pivot;
    double west{}, south{}, east{}, north{};
    int columns{}, rows{};
    double stepX{}, stepY{};
    std::vector<Surface> surfaces;
    std::string identity;

    explicit Grid(SeparationGrid grid)
        : name(std::move(grid.name)), pivot(std::move(grid.pivot)), west(grid.west), south(grid.south),
          east(grid.east), north(grid.north), columns(grid.columns), rows(grid.rows) {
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
        stepX = (east - west) / (columns - 1);
        stepY = (north - south) / (rows - 1);
        const auto nodes = static_cast<std::size_t>(columns) * rows;
        Xxh64 digest;
        const auto hash = [&](const auto& value) { digest.add(&value, sizeof value); };
        const auto hashText = [&](const std::string& text) { digest.add(text.data(), text.size() + 1); };
        hashText(pivot.id);
        hashText(grid.provenance);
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
        return Zero{height, uncertainty, continued};
    }
};

VerticalDatumModel::VerticalDatumModel() = default;
VerticalDatumModel::~VerticalDatumModel() = default;
VerticalDatumModel::VerticalDatumModel(const VerticalDatumModel&) = default;
VerticalDatumModel& VerticalDatumModel::operator=(const VerticalDatumModel&) = default;
VerticalDatumModel::VerticalDatumModel(VerticalDatumModel&&) noexcept = default;
VerticalDatumModel& VerticalDatumModel::operator=(VerticalDatumModel&&) noexcept = default;

VerticalDatumModel::VerticalDatumModel(std::vector<SeparationGrid> grids) {
    for (auto& grid : grids) grids_.push_back(std::make_shared<const Grid>(std::move(grid)));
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
        const auto source = grid->zero(from, longitude, latitude);
        if (!source) continue;
        const auto target = grid->zero(to, longitude, latitude);
        if (!target) continue;
        // z_pivot = z_from + zero_from = z_to + zero_to.
        return DatumSeparation{source->height - target->height, std::hypot(source->uncertainty, target->uncertainty),
                               source->continued || target->continued};
    }
    return std::nullopt;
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

VerticalDatumModel VerticalDatumModel::subset(double west, double south, double east, double north) const {
    VerticalDatumModel result;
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

std::shared_ptr<const VerticalDatumModel> loadLocalDatumGrids(const std::filesystem::path& manifest) {
    registerGdalDrivers();
    CPLJSONDocument document;
    if (!std::filesystem::is_regular_file(manifest) || !document.Load(manifest.string())) {
        throw std::runtime_error("Cannot read datum-grid manifest " + manifest.string());
    }
    const auto grids = document.GetRoot().GetArray("grids");
    if (grids.Size() == 0) throw std::runtime_error("No vertical datum grids in " + manifest.string());
    std::vector<SeparationGrid> result;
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
        grid.provenance = text("provider") + '/' + text("version") + '/' + text("epoch");
        if (text("units") != "m" || text("positive") != "up") {
            throw std::runtime_error("Datum grid samples must be metres positive up in the stated pivot");
        }
        const auto surfaces = entry.GetArray("surfaces");
        for (const auto& surface : surfaces) {
            const auto raster = surface.GetString("file");
            const auto datum = surface.GetString("datum");
            if (raster.empty() || datum.empty()) throw std::runtime_error("Datum grid surface requires file and datum");
            auto values = loadGridRaster(manifest.parent_path() / raster);
            if (grid.surfaces.empty()) {
                grid.west = values.bounds[0];
                grid.south = values.bounds[1];
                grid.east = values.bounds[2];
                grid.north = values.bounds[3];
                grid.columns = values.columns;
                grid.rows = values.rows;
            } else if (values.columns != grid.columns || values.rows != grid.rows ||
                       values.bounds != std::array{grid.west, grid.south, grid.east, grid.north}) {
                throw std::runtime_error("Surfaces in " + grid.name + " must share the same sampling grid");
            }
            std::vector<float> uncertainty;
            if (const auto spread = surface.GetString("uncertainty_file"); !spread.empty()) {
                auto source = loadGridRaster(manifest.parent_path() / spread);
                if (source.columns != values.columns || source.rows != values.rows || source.bounds != values.bounds) {
                    throw std::runtime_error("Uncertainty in " + grid.name + " must share the same sampling grid");
                }
                uncertainty = std::move(source.samples);
            } else {
                const auto spreadMetres = surface.GetDouble("uncertainty_m", noValue);
                uncertainty.assign(values.samples.size(), static_cast<float>(spreadMetres));
            }
            grid.surfaces.push_back({VerticalDatum{datum}, std::move(values.samples), std::move(uncertainty), {}});
        }
        result.push_back(std::move(grid));
    }
    return std::make_shared<const VerticalDatumModel>(std::move(result));
}

} // namespace chart
