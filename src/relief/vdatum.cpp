/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vdatum.hpp"
#include "downloader/downloads.hpp"
#include "relief/relief_profile.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <exception>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include <unistd.h>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Surface = VdatumSeparations::Surface;
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
constexpr auto answersFile = "answers.txt";
// VDatum relates EGM2008 a little beyond the boxes below, so EGM2008 nodes
// just outside them can still be asked for.
constexpr double geodeticMargin = 0.5;
// Added to carried MLLW's uncertainty for each lattice step from water.
constexpr double continuationUncertainty = 0.1;
// The widest node spacing, 8°, reached at zoom 5. Wider tiles are sampled
// only where they meet the regions below, so their nodes still fall inside.
constexpr int widestStep = 256;

// VDatum regions with the frames their tidal models accept. Regions are
// tried in this order where their boxes overlap.
struct Region {
    const char* name;
    const char* pivot;
    const char* tidalFrame;
    double west, south, east, north;

    [[nodiscard]] bool contains(double longitude, double latitude, double margin = 0) const {
        return longitude >= west - margin && longitude <= east + margin && latitude >= south - margin &&
               latitude <= north + margin;
    }
};

constexpr std::array regions{
    Region{"westcoast", "NAVD88", "IGS14", -126.0, 31.5, -116.5, 49.5},
    Region{"wgom", "NAVD88", "IGS14", -98.0, 25.0, -88.0, 31.5},
    Region{"chesapeak_delaware", "NAVD88", "IGS14", -77.8, 36.3, -74.4, 40.7},
    Region{"prvi", "PRVD02", "NAD83_2011", -68.2, 17.6, -65.1, 18.7},
    Region{"contiguous", "NAVD88", "NAD83_2011", -98.0, 24.0, -66.5, 47.9},
};

double degrees(int index) { return static_cast<double>(index) / VdatumLattice::perDegree; }

struct Box {
    double west, south, east, north;
};

// The box around every region, with the EGM2008 margin.
constexpr Box coverage() {
    Box box{regions[0].west, regions[0].south, regions[0].east, regions[0].north};
    for (const auto& region : regions) {
        box = {std::min(box.west, region.west), std::min(box.south, region.south), std::max(box.east, region.east),
               std::max(box.north, region.north)};
    }
    return {box.west - geodeticMargin, box.south - geodeticMargin, box.east + geodeticMargin,
            box.north + geodeticMargin};
}

double margin(Surface surface) { return surface == Surface::egm2008 ? geodeticMargin : 0; }

bool reachable(Surface surface, int column, int row) {
    return std::ranges::any_of(regions, [&](const Region& region) {
        return region.contains(degrees(column), degrees(row), margin(surface));
    });
}

int floorTo(double value, int step) {
    return static_cast<int>(std::floor(value * VdatumLattice::perDegree / step)) * step;
}

int ceilTo(double value, int step) {
    return static_cast<int>(std::ceil(value * VdatumLattice::perDegree / step)) * step;
}

int floorStep(int index, int step) {
    return (index >= 0 ? index / step : -((-index + step - 1) / step)) * step;
}

std::string_view surfaceName(Surface surface) { return surface == Surface::mllw ? "MLLW" : "EGM2008"; }

std::string requestUrl(Surface surface, const Region& region, int column, int row) {
    const bool geodetic = surface == Surface::egm2008;
    std::ostringstream url;
    url.imbue(std::locale::classic());
    url << std::fixed << std::setprecision(5) << "https://vdatum.noaa.gov/vdatumweb/api/convert?s_x="
        << degrees(column) << "&s_y=" << degrees(row) << "&s_z=0&region=" << region.name
        << "&s_h_frame=" << (geodetic ? "WGS84_G1674" : region.tidalFrame) << "&s_coor=geo&s_v_frame="
        << surfaceName(surface) << "&s_v_unit=m&s_v_elevation=height" << (geodetic ? "&s_v_geoid=egm2008" : "")
        << "&t_h_frame=NAD83_2011&t_coor=geo&t_v_frame=" << region.pivot << "&t_v_unit=m&t_v_elevation=height";
    return url.str();
}

// A field of VDatum's flat JSON answer, quoted or not.
std::optional<std::string_view> field(std::string_view body, std::string_view name) {
    const auto key = "\"" + std::string(name) + "\":";
    auto position = body.find(key);
    if (position == std::string_view::npos) return std::nullopt;
    position += key.size();
    while (position < body.size() && body[position] == ' ') ++position;
    if (position < body.size() && body[position] == '"') {
        const auto end = body.find('"', ++position);
        if (end == std::string_view::npos) return std::nullopt;
        return body.substr(position, end - position);
    }
    const auto end = body.find_first_of(",}", position);
    return body.substr(position, end == std::string_view::npos ? end : end - position);
}

// nullopt for text that is not a number; "NaN" reads as NaN.
std::optional<double> parse(std::string_view text) {
    double value{};
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return value;
}

double number(std::string_view text) {
    const auto value = parse(text);
    return value && std::isfinite(*value) ? *value : nan;
}

std::string httpsAnswer(const fs::path& directory, const std::string& url, std::stop_token stop) {
    fs::create_directories(directory);
    auto pattern = (directory / ".answer-XXXXXX").string();
    const int descriptor = ::mkstemp(pattern.data());
    if (descriptor < 0) throw std::system_error(errno, std::generic_category(), "Create VDatum answer file");
    ::close(descriptor);
    struct Remove {
        fs::path path;
        ~Remove() {
            std::error_code error;
            fs::remove(path, error);
        }
    } const answer{pattern};
    downloadVdatumAnswer(url, answer.path, stop);
    std::ifstream input(answer.path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

// Calls visit(column, row) for each node of the square ring `distance`
// steps around a node.
template<class Visit>
void ring(int column, int row, int step, int distance, Visit visit) {
    for (int i = -distance; i <= distance; ++i) {
        for (int j = -distance; j <= distance; ++j) {
            if (std::max(std::abs(i), std::abs(j)) == distance) visit(column + i * step, row + j * step);
        }
    }
}

void write(std::ostream& output, double value) {
    if (std::isfinite(value)) output << value;
    else output << "nan";
}

} // namespace

VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north, bool tidal) {
    VdatumLattice lattice;
    const int step = 1 << std::clamp(13 - zoom, 0, 12);
    lattice.step = std::min(step, widestStep);
    lattice.geodetic = std::max(16, lattice.step);
    if (constexpr auto box = coverage();
        step > widestStep && west <= box.east && east >= box.west && south <= box.north && north >= box.south) {
        west = std::max(west, box.west);
        south = std::max(south, box.south);
        east = std::min(east, box.east);
        north = std::min(north, box.north);
    }
    lattice.tidal = tidal;
    lattice.west = floorTo(west, lattice.step);
    lattice.south = floorTo(south, lattice.step);
    lattice.east = std::max(ceilTo(east, lattice.step), lattice.west + lattice.step);
    lattice.north = std::max(ceilTo(north, lattice.step), lattice.south + lattice.step);
    return lattice;
}

VdatumSeparations::VdatumSeparations(fs::path directory, unsigned requests, VdatumTransport transport)
    : directory_(std::move(directory)), transport_(std::move(transport)), requests_(std::max(1U, requests)) {
    if (!transport_) {
        transport_ = [directory = directory_](const std::string& url, std::stop_token stop) {
            return httpsAnswer(directory, url, stop);
        };
    }
}

bool VdatumSeparations::covers(const VdatumLattice& lattice) {
    return std::ranges::any_of(regions, [&](const Region& region) {
        return degrees(lattice.west) <= region.east && degrees(lattice.east) >= region.west &&
               degrees(lattice.south) <= region.north && degrees(lattice.north) >= region.south;
    });
}

std::optional<VerticalDatumModel> VdatumSeparations::stored(const VdatumLattice& lattice) {
    const std::lock_guard lock(mutex_);
    load();
    if (!missing(lattice).empty()) return std::nullopt;
    return model(lattice);
}

VerticalDatumModel VdatumSeparations::fetch(const VdatumLattice& lattice, std::stop_token stop) {
    // Land nodes ask one more ring at a time until they meet water.
    for (;;) {
        std::vector<Key> wanted;
        {
            const std::lock_guard lock(mutex_);
            load();
            wanted = missing(lattice);
            if (wanted.empty()) return model(lattice);
        }
        ask(wanted, stop);
    }
}

bool VdatumSeparations::known(Surface surface, int column, int row) const {
    return !reachable(surface, column, row) || answers_.contains({surface, column, row});
}

const VdatumSeparations::Answer* VdatumSeparations::water(int column, int row) const {
    const auto found = answers_.find({Surface::mllw, column, row});
    return found != answers_.end() && std::isfinite(found->second.zero) ? &found->second : nullptr;
}

void VdatumSeparations::ask(const std::vector<Key>& wanted, std::stop_token stop) {
    if (wanted.empty()) return;
    const relief_profile::Scope timer(relief_profile::Stage::datumFetch);
    std::stop_source failed;
    const std::stop_callback forward(stop, [&failed] { failed.request_stop(); });
    std::atomic<std::size_t> next{0};
    std::exception_ptr error;
    {
        std::vector<std::jthread> workers;
        for (std::size_t i = 0; i < std::min<std::size_t>(requests_, wanted.size()); ++i) {
            workers.emplace_back([&] {
                for (auto index = next++; index < wanted.size() && !failed.stop_requested(); index = next++) {
                    const auto& [surface, column, row] = wanted[index];
                    try {
                        const auto answer = query(surface, column, row, failed.get_token());
                        const std::lock_guard lock(mutex_);
                        record(wanted[index], answer);
                    } catch (...) {
                        const std::lock_guard lock(mutex_);
                        if (!error) error = std::current_exception();
                        failed.request_stop();
                    }
                }
            });
        }
    }
    if (error) std::rethrow_exception(error);
    if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
}

void VdatumSeparations::load() {
    if (loaded_) return;
    loaded_ = true;
    std::ifstream input(directory_ / answersFile);
    for (std::string line; std::getline(input, line);) {
        std::istringstream fields(line);
        fields.imbue(std::locale::classic());
        std::string surface, pivot, zero, spread;
        int column{}, row{};
        if (!(fields >> surface >> column >> row >> pivot >> zero >> spread)) continue;
        if (surface != "MLLW" && surface != "EGM2008") continue;
        answers_[{surface == "MLLW" ? Surface::mllw : Surface::egm2008, column, row}] =
            {number(zero), number(spread), pivot == "-" ? std::string{} : pivot};
    }
}

std::vector<VdatumSeparations::Key> VdatumSeparations::missing(const VdatumLattice& lattice) const {
    std::set<Key> result;
    const auto want = [&](Surface surface, int column, int row) {
        if (!known(surface, column, row)) result.emplace(surface, column, row);
    };
    const int geodetic = lattice.geodetic;
    for (int row = floorStep(lattice.south, geodetic); row <= lattice.north + geodetic - 1; row += geodetic) {
        for (int column = floorStep(lattice.west, geodetic); column <= lattice.east + geodetic - 1;
             column += geodetic) {
            want(Surface::egm2008, column, row);
        }
    }
    if (!lattice.tidal) return {result.begin(), result.end()};
    for (int row = lattice.south; row <= lattice.north; row += lattice.step) {
        for (int column = lattice.west; column <= lattice.east; column += lattice.step) {
            if (!known(Surface::mllw, column, row)) {
                want(Surface::mllw, column, row);
                continue;
            }
            // A land node needs each ring around it up to the first with water.
            for (int distance = 1; !water(column, row) && distance <= continuationRings; ++distance) {
                bool complete = true, wet = false;
                ring(column, row, lattice.step, distance, [&](int c, int r) {
                    complete &= known(Surface::mllw, c, r);
                    wet |= water(c, r) != nullptr;
                    want(Surface::mllw, c, r);
                });
                if (!complete || wet) break;
            }
        }
    }
    return {result.begin(), result.end()};
}

VdatumSeparations::Answer VdatumSeparations::query(Surface surface, int column, int row, std::stop_token stop) {
    for (const auto& region : regions) {
        if (!region.contains(degrees(column), degrees(row), margin(surface))) continue;
        if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
        relief_profile::count(relief_profile::Counter::vdatumRequests);
        const auto body = transport_(requestUrl(surface, region, column, row), stop);
        // A point outside the region, or a frame it does not serve.
        if (body.find("\"errorCode\"") != std::string::npos) continue;
        const auto height = field(body, "t_z");
        if (!height) throw std::runtime_error(std::string("VDatum gave no height in region ") + region.name);
        const auto zero = parse(*height);
        if (!zero) throw std::runtime_error("VDatum gave a malformed height in region " + std::string(region.name));
        // VDatum answers -999999 outside its tidal model, mostly on land.
        if (!std::isfinite(*zero) || std::abs(*zero) > 100) return {nan, nan, region.pivot};
        return {*zero, number(field(body, "uncertainty").value_or("")), region.pivot};
    }
    return {nan, nan, {}};
}

void VdatumSeparations::record(const Key& key, const Answer& answer) {
    answers_[key] = answer;
    std::error_code error;
    fs::create_directories(directory_, error);
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << surfaceName(std::get<0>(key)) << ' ' << std::get<1>(key) << ' ' << std::get<2>(key) << ' '
         << (answer.pivot.empty() ? "-" : answer.pivot) << ' '
         << std::setprecision(std::numeric_limits<double>::max_digits10);
    write(line, answer.zero);
    line << ' ';
    write(line, answer.uncertainty);
    line << '\n';
    std::ofstream output(directory_ / answersFile, std::ios::app);
    output << line.str();
}

VerticalDatumModel VdatumSeparations::model(const VdatumLattice& lattice) const {
    const auto find = [&](Surface surface, int column, int row) -> const Answer* {
        const auto found = answers_.find({surface, column, row});
        return found == answers_.end() ? nullptr : &found->second;
    };
    // One pivot per grid: the datum most nodes of the lattice were answered in.
    std::map<std::string, int> votes;
    const int geodetic = lattice.geodetic;
    for (int row = floorStep(lattice.south, geodetic); row <= lattice.north + geodetic - 1; row += geodetic) {
        for (int column = floorStep(lattice.west, geodetic); column <= lattice.east + geodetic - 1;
             column += geodetic) {
            if (const auto* answer = find(Surface::egm2008, column, row); answer && std::isfinite(answer->zero)) {
                ++votes[answer->pivot];
            }
        }
    }
    for (int row = lattice.south; lattice.tidal && row <= lattice.north; row += lattice.step) {
        for (int column = lattice.west; column <= lattice.east; column += lattice.step) {
            if (const auto* answer = find(Surface::mllw, column, row); answer && std::isfinite(answer->zero)) {
                ++votes[answer->pivot];
            }
        }
    }
    if (votes.empty()) return {};
    const auto pivot = std::ranges::max_element(votes, {}, [](const auto& vote) { return vote.second; })->first;
    const auto zero = [&](Surface surface, int column, int row) -> std::pair<double, double> {
        const auto* answer = find(surface, column, row);
        if (!answer || answer->pivot != pivot || !std::isfinite(answer->zero)) return {nan, nan};
        return {answer->zero, answer->uncertainty};
    };
    // MLLW at a node, or over land the mean of the nearest ring of water
    // nodes. It depends only on the node and its rings, never on the
    // lattice, so tiles that share a node agree on it.
    struct Tide {
        double zero, uncertainty;
        bool continued;
    };
    const auto tide = [&](int column, int row) -> Tide {
        if (const auto [value, spread] = zero(Surface::mllw, column, row); std::isfinite(value)) {
            return {value, spread, false};
        }
        for (int distance = 1; distance <= continuationRings; ++distance) {
            double sum = 0, spread = 0;
            int count = 0;
            ring(column, row, lattice.step, distance, [&](int c, int r) {
                const auto [value, uncertainty] = zero(Surface::mllw, c, r);
                if (!std::isfinite(value)) return;
                sum += value;
                if (!std::isnan(uncertainty)) spread = std::max(spread, uncertainty);
                ++count;
            });
            if (count > 0) return {sum / count, spread + continuationUncertainty * distance, true};
        }
        return {nan, nan, false};
    };
    // EGM2008 between its coarser nodes, defined only where every
    // contributing node is.
    const auto geoid = [&](int column, int row) -> std::pair<double, double> {
        const int x0 = floorStep(column, geodetic), y0 = floorStep(row, geodetic);
        const double fx = static_cast<double>(column - x0) / geodetic;
        const double fy = static_cast<double>(row - y0) / geodetic;
        double height = 0, spread = 0;
        for (const auto& [dx, dy, weight] :
             {std::tuple{0, 0, (1 - fx) * (1 - fy)}, std::tuple{1, 0, fx * (1 - fy)},
              std::tuple{0, 1, (1 - fx) * fy}, std::tuple{1, 1, fx * fy}}) {
            if (weight <= 0) continue;
            const auto [value, uncertainty] = zero(Surface::egm2008, x0 + dx * geodetic, y0 + dy * geodetic);
            if (!std::isfinite(value)) return {nan, nan};
            height += weight * value;
            spread = std::isnan(uncertainty) || std::isnan(spread) ? nan : std::max(spread, uncertainty);
        }
        return {height, spread};
    };
    SeparationGrid grid;
    grid.name = "vdatum:" + std::to_string(lattice.step) + ':' + std::to_string(lattice.west) + ':' +
                std::to_string(lattice.south) + ':' + std::to_string(lattice.east) + ':' +
                std::to_string(lattice.north);
    grid.pivot = {pivot};
    grid.west = degrees(lattice.west);
    grid.south = degrees(lattice.south);
    grid.east = degrees(lattice.east);
    grid.north = degrees(lattice.north);
    grid.columns = (lattice.east - lattice.west) / lattice.step + 1;
    grid.rows = (lattice.north - lattice.south) / lattice.step + 1;
    grid.surfaces.push_back({VerticalDatum::egm2008(), {}, {}, {}});
    if (lattice.tidal) grid.surfaces.push_back({VerticalDatum::s57(12, "VDatum"), {}, {}, {}});
    for (int row = lattice.north; row >= lattice.south; row -= lattice.step) {
        for (int column = lattice.west; column <= lattice.east; column += lattice.step) {
            const auto [height, spread] = geoid(column, row);
            grid.surfaces[0].zero.push_back(static_cast<float>(height));
            grid.surfaces[0].uncertainty.push_back(static_cast<float>(spread));
            if (!lattice.tidal) continue;
            const auto [value, uncertainty, continued] = tide(column, row);
            grid.surfaces[1].zero.push_back(static_cast<float>(value));
            grid.surfaces[1].uncertainty.push_back(static_cast<float>(uncertainty));
            grid.surfaces[1].continued.push_back(continued ? 1 : 0);
        }
    }
    std::vector<SeparationGrid> grids;
    grids.push_back(std::move(grid));
    return VerticalDatumModel(std::move(grids));
}

} // namespace chart
