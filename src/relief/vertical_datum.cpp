/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vertical_datum.hpp"
#include "util/xxhash64.hpp"

#include "datum_grids.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iomanip>
#include <limits>
#include <map>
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

constexpr float missing = std::numeric_limits<float>::quiet_NaN();
// Added to a continued node's uncertainty for each grid step from water.
constexpr float continuationUncertainty = 0.1F;

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) return {};
    const auto last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

double parseNumber(std::string_view text, const std::string& grid) {
    text = trim(text);
    if (text == "nan") return std::numeric_limits<double>::quiet_NaN();
    double value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(value)) {
        throw std::runtime_error("Invalid number '" + std::string(text) + "' in vertical datum grid " + grid);
    }
    return value;
}

std::vector<std::string_view> words(std::string_view line) {
    std::vector<std::string_view> result;
    while (!(line = trim(line)).empty()) {
        const auto end = line.find_first_of(" \t");
        result.push_back(line.substr(0, end));
        if (end == std::string_view::npos) break;
        line.remove_prefix(end);
    }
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
        bool tidal{};
        std::vector<float> zero;
        std::vector<float> uncertainty;
        std::vector<std::uint8_t> continued;
    };

    struct Zero {
        double height;
        double uncertainty;
        bool continued;
    };

    Region region;
    VerticalDatum pivot;
    double stepX{}, stepY{};
    std::vector<Surface> surfaces;
    std::string identity;

    [[nodiscard]] bool contains(double longitude, double latitude) const {
        return longitude >= region.west && longitude <= region.east && latitude >= region.south &&
               latitude <= region.north;
    }

    [[nodiscard]] bool holds(const VerticalDatum& datum) const {
        return datum == pivot || std::ranges::any_of(surfaces, [&](const auto& s) { return s.datum == datum; });
    }

    [[nodiscard]] std::optional<Zero> zero(const VerticalDatum& datum, double longitude, double latitude) const {
        if (!contains(longitude, latitude)) return std::nullopt;
        if (datum == pivot) return Zero{0, 0, false};
        const auto found = std::ranges::find(surfaces, datum, &Surface::datum);
        if (found == surfaces.end()) return std::nullopt;
        const double x = std::clamp((longitude - region.west) / stepX, 0.0, region.columns - 1.0);
        const double y = std::clamp((region.north - latitude) / stepY, 0.0, region.rows - 1.0);
        const int col = std::min(static_cast<int>(x), region.columns - 2);
        const int row = std::min(static_cast<int>(y), region.rows - 2);
        const double fx = x - col, fy = y - row;
        const std::array weights{(1 - fx) * (1 - fy), fx * (1 - fy), (1 - fx) * fy, fx * fy};
        const auto index = [&](int c, int r) { return static_cast<std::size_t>(r) * region.columns + c; };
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
    void continueTidal(Surface& surface) {
        const int columns = region.columns, rows = region.rows;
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
                    ++region.continuedNodes;
                    changed = true;
                }
            }
            surface.zero = std::move(zero);
            surface.uncertainty = std::move(uncertainty);
        }
    }

    static Grid parse(std::string_view text) {
        Grid grid;
        std::map<std::string, std::string, std::less<>> header;
        std::vector<std::vector<std::string_view>> surfaceLines;
        std::size_t position = 0;
        const auto nextLine = [&]() -> std::optional<std::string_view> {
            if (position >= text.size()) return std::nullopt;
            const auto end = text.find('\n', position);
            const auto line = text.substr(position, end == std::string_view::npos ? end : end - position);
            position = end == std::string_view::npos ? text.size() : end + 1;
            return trim(line);
        };
        if (nextLine() != "BBN-VERTICAL-SEPARATION-GRID 1") {
            throw std::runtime_error("Not a version 1 vertical datum grid");
        }
        for (auto line = nextLine(); ; line = nextLine()) {
            if (!line) throw std::runtime_error("Vertical datum grid has no data section");
            if (line->empty() || line->starts_with('#')) continue;
            if (*line == "data") break;
            const auto space = line->find(' ');
            const auto key = std::string(line->substr(0, space));
            const auto value = space == std::string_view::npos ? std::string_view{} : trim(line->substr(space));
            if (key == "surface") {
                surfaceLines.push_back(words(value));
            } else if (!header.emplace(key, std::string(value)).second) {
                throw std::runtime_error("Repeated '" + key + "' in vertical datum grid");
            }
        }
        const auto field = [&](const char* key) -> const std::string& {
            const auto found = header.find(key);
            if (found == header.end() || found->second.empty()) {
                throw std::runtime_error(std::string("Vertical datum grid lacks '") + key + "'");
            }
            return found->second;
        };
        auto& region = grid.region;
        region.name = field("name");
        region.title = field("title");
        region.model = field("model");
        region.version = field("model-version");
        region.pivot = field("pivot");
        grid.pivot = {region.pivot};
        region.west = parseNumber(field("west"), region.name);
        region.south = parseNumber(field("south"), region.name);
        region.east = parseNumber(field("east"), region.name);
        region.north = parseNumber(field("north"), region.name);
        region.columns = static_cast<int>(parseNumber(field("columns"), region.name));
        region.rows = static_cast<int>(parseNumber(field("rows"), region.name));
        if (!grid.pivot.known() || !(region.west < region.east) || !(region.south < region.north) ||
            region.west < -180 || region.east > 180 || region.south < -90 || region.north > 90 ||
            region.columns < 2 || region.rows < 2 || region.columns > 4096 || region.rows > 4096) {
            throw std::runtime_error("Invalid extent in vertical datum grid " + region.name);
        }
        grid.stepX = (region.east - region.west) / (region.columns - 1);
        grid.stepY = (region.north - region.south) / (region.rows - 1);
        const auto nodes = static_cast<std::size_t>(region.columns) * region.rows;
        for (const auto& line : surfaceLines) {
            if (line.size() != 3 || (line[2] != "tidal" && line[2] != "geodetic")) {
                throw std::runtime_error("Invalid surface in vertical datum grid " + region.name);
            }
            Surface surface{{std::string(line[1])}, line[2] == "tidal", {}, {}, {}};
            if (!surface.datum.known() || surface.datum == grid.pivot || grid.holds(surface.datum)) {
                throw std::runtime_error("Invalid or repeated datum in vertical datum grid " + region.name);
            }
            surface.zero.reserve(nodes);
            surface.uncertainty.reserve(nodes);
            surface.continued.assign(nodes, 0);
            region.datums.push_back(surface.datum.id);
            grid.surfaces.push_back(std::move(surface));
        }
        if (grid.surfaces.empty()) throw std::runtime_error("Vertical datum grid has no surfaces");
        std::size_t count = 0;
        for (auto line = nextLine(); line; line = nextLine()) {
            if (line->empty() || line->starts_with('#')) continue;
            const auto values = words(*line);
            if (values.size() != grid.surfaces.size() * 2 || count == nodes) {
                throw std::runtime_error("Invalid node row in vertical datum grid " + region.name);
            }
            for (std::size_t s = 0; s < grid.surfaces.size(); ++s) {
                const auto zero = parseNumber(values[s * 2], region.name);
                const auto spread = parseNumber(values[s * 2 + 1], region.name);
                if (std::abs(zero) > 100 || spread < 0 || spread > 100) {
                    throw std::runtime_error("Implausible node in vertical datum grid " + region.name);
                }
                grid.surfaces[s].zero.push_back(static_cast<float>(zero));
                grid.surfaces[s].uncertainty.push_back(static_cast<float>(spread));
            }
            ++count;
        }
        if (count != nodes) throw std::runtime_error("Vertical datum grid " + region.name + " is incomplete");
        for (auto& surface : grid.surfaces) {
            if (surface.tidal) grid.continueTidal(surface);
        }
        Xxh64 digest;
        digest.add(text.data(), text.size());
        std::ostringstream identity;
        identity << region.name << '@' << region.version << '#' << std::hex << std::setw(16) << std::setfill('0')
                 << digest.value();
        grid.identity = identity.str();
        return grid;
    }
};

VerticalDatumModel::VerticalDatumModel() = default;
VerticalDatumModel::~VerticalDatumModel() = default;
VerticalDatumModel::VerticalDatumModel(const VerticalDatumModel&) = default;
VerticalDatumModel& VerticalDatumModel::operator=(const VerticalDatumModel&) = default;
VerticalDatumModel::VerticalDatumModel(VerticalDatumModel&&) noexcept = default;
VerticalDatumModel& VerticalDatumModel::operator=(VerticalDatumModel&&) noexcept = default;

VerticalDatumModel VerticalDatumModel::parse(std::span<const std::string_view> grids) {
    VerticalDatumModel model;
    for (const auto text : grids) {
        try {
            model.grids_.push_back(std::make_shared<const Grid>(Grid::parse(text)));
        } catch (const std::runtime_error& error) {
            throw std::runtime_error(std::string("Vertical datum model: ") + error.what());
        }
    }
    // Overlapping grids are consulted in name order, so the answer never
    // depends on the order the grids were supplied in.
    std::ranges::sort(model.grids_, {}, [](const auto& grid) { return grid->region.name; });
    for (std::size_t i = 1; i < model.grids_.size(); ++i) {
        if (model.grids_[i]->region.name == model.grids_[i - 1]->region.name) {
            throw std::runtime_error("Vertical datum model: repeated grid " + model.grids_[i]->region.name);
        }
    }
    model.identity_.clear();
    for (const auto& grid : model.grids_) model.identity_ += (model.identity_.empty() ? "" : ";") + grid->identity;
    if (model.identity_.empty()) model.identity_ = "none";
    return model;
}

const VerticalDatumModel& VerticalDatumModel::standard() {
    static const VerticalDatumModel model = parse(embeddedDatumGrids);
    return model;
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
        const auto& r = grid->region;
        return grid->holds(from) && grid->holds(to) && west <= r.east && east >= r.west && south <= r.north &&
               north >= r.south;
    });
}

std::vector<VerticalDatumModel::Region> VerticalDatumModel::regions() const {
    std::vector<Region> result;
    for (const auto& grid : grids_) result.push_back(grid->region);
    return result;
}

} // namespace chart
