/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vertical_datum.hpp"
#include "util/xxhash64.hpp"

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

// Added to a continued node's uncertainty for each grid step from water.
constexpr float continuationUncertainty = 0.1F;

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
        for (const double edge : {west, south, east, north}) hash(edge);
        hash(columns);
        hash(rows);
        for (auto& source : grid.surfaces) {
            if (!source.datum.known() || holds(source.datum)) throw invalid("unknown or repeated datum");
            if (source.zero.size() != nodes || source.uncertainty.size() != nodes) {
                throw invalid("wrong number of nodes");
            }
            for (std::size_t i = 0; i < nodes; ++i) {
                const auto zero = source.zero[i], spread = source.uncertainty[i];
                if (std::abs(zero) > 100 || spread < 0 || spread > 100) throw invalid("implausible node");
            }
            hashText(source.datum.id);
            hash(source.tidal);
            digest.add(source.zero.data(), nodes * sizeof(float));
            digest.add(source.uncertainty.data(), nodes * sizeof(float));
            surfaces.push_back({std::move(source.datum), std::move(source.zero), std::move(source.uncertainty),
                                std::vector<std::uint8_t>(nodes, 0)});
            if (source.tidal) continueTidal(surfaces.back());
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

    // Carries a tidal surface over nodes outside its model (mostly land) by
    // averaging its defined neighbours, one ring of nodes at a time, so a
    // land elevation near the coast can be expressed in the chart datum.
    void continueTidal(Surface& surface) const {
        for (bool changed = true; changed;) {
            changed = false;
            auto zero = surface.zero;
            auto uncertainty = surface.uncertainty;
            for (int r = 0; r < rows; ++r) {
                for (int c = 0; c < columns; ++c) {
                    const auto i = static_cast<std::size_t>(r) * columns + c;
                    if (std::isfinite(surface.zero[i])) continue;
                    double sum = 0, spread = 0;
                    int count = 0;
                    for (int dr = -1; dr <= 1; ++dr) {
                        for (int dc = -1; dc <= 1; ++dc) {
                            const int nr = r + dr, nc = c + dc;
                            if ((dr == 0 && dc == 0) || nr < 0 || nc < 0 || nr >= rows || nc >= columns) continue;
                            const auto j = static_cast<std::size_t>(nr) * columns + nc;
                            if (!std::isfinite(surface.zero[j])) continue;
                            sum += surface.zero[j];
                            spread = std::isnan(surface.uncertainty[j]) ? spread
                                                                         : std::max<double>(spread, surface.uncertainty[j]);
                            ++count;
                        }
                    }
                    if (count == 0) continue;
                    zero[i] = static_cast<float>(sum / count);
                    uncertainty[i] = static_cast<float>(spread) + continuationUncertainty;
                    surface.continued[i] = 1;
                    changed = true;
                }
            }
            surface.zero = std::move(zero);
            surface.uncertainty = std::move(uncertainty);
        }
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
        return grid->holds(from) && grid->holds(to) && west <= grid->east && east >= grid->west &&
               south <= grid->north && north >= grid->south;
    });
}

} // namespace chart
