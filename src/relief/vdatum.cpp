/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "relief/vdatum.hpp"
#include "downloader/downloads.hpp"
#include "relief/relief_profile.hpp"
#include "util/cache_file.hpp"
#include "util/xxhash64.hpp"

#include <cpl_json.h>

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

#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Surface = VdatumSeparations::Surface;
constexpr double nan = std::numeric_limits<double>::quiet_NaN();
// VDatum relates EGM2008 a little beyond the boxes below, so EGM2008 nodes
// just outside them can still be asked for.
constexpr double geodeticMargin = 0.5;
// Added to carried MLLW's uncertainty for each lattice step from water.
constexpr double continuationUncertainty = 0.1;
// The widest node spacing, 8°, reached at zoom 5. Wider tiles are sampled
// only where they meet the regions below, so their nodes still fall inside.
constexpr int widestStep = 256;
// Large overview tiles can use an authoritative local grid. Sampling the API
// at multi-degree intervals does not establish a continuous tidal surface.
constexpr int widestApiStep = 16; // 1/2 degree, for geodetic surfaces.
constexpr int widestTidalStep = 8; // 1/4 degree.
constexpr int continuationDistance = 6; // 6/32 degree, independent of tile zoom.
constexpr auto maximumLatticeNodes = 4096;
constexpr auto maximumMemorySamples = 32768;
int ringsFor(const VdatumLattice& lattice) {
    return std::min(VdatumSeparations::continuationRings, continuationDistance / lattice.step);
}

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

std::string_view surfaceName(Surface surface) {
    switch (surface) {
    case Surface::mllw: return "MLLW";
    case Surface::mlw: return "MLW";
    case Surface::msl: return "LMSL";
    case Surface::egm2008: return "EGM2008";
    }
    return {};
}

std::optional<Surface> tidalSurface(const VerticalDatum& frame) {
    if (frame == VerticalDatum::mllw()) return Surface::mllw;
    if (frame == VerticalDatum::mlw()) return Surface::mlw;
    if (frame == VerticalDatum::msl()) return Surface::msl;
    return std::nullopt;
}

std::string requestUrl(Surface surface, const Region& region, int column, int row,
                       const VdatumCachePolicy& policy) {
    const bool geodetic = surface == Surface::egm2008;
    std::ostringstream url;
    url.imbue(std::locale::classic());
    url << std::fixed << std::setprecision(5) << "https://vdatum.noaa.gov/vdatumweb/api/convert?s_x="
        << degrees(column) << "&s_y=" << degrees(row) << "&s_z=0&region=" << region.name
        << "&s_h_frame=" << (geodetic ? "WGS84_G1674" : region.tidalFrame) << "&s_coor=geo&s_v_frame="
        << surfaceName(surface) << "&s_v_unit=m&s_v_elevation=height" << (geodetic ? "&s_v_geoid=egm2008" : "")
        << "&t_h_frame=NAD83_2011&t_coor=geo&t_v_frame=" << region.pivot << "&t_v_unit=m&t_v_elevation=height";
    if (policy.sourceEpoch) url << "&epoch_in=" << *policy.sourceEpoch;
    if (policy.targetEpoch) url << "&epoch_out=" << *policy.targetEpoch;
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

std::string cacheIdentity(const VdatumCachePolicy& policy) {
    std::ostringstream value;
    value.imbue(std::locale::classic());
    value << "NOAA VDatum API convert2/WGS84_G1674/NAD83_2011/IGS14/" << policy.modelVersion << '/'
          << std::fixed << std::setprecision(5) << policy.sourceEpoch.value_or(0) << '/'
          << policy.targetEpoch.value_or(0);
    const auto text = value.str();
    Xxh64 digest;
    digest.add(text.data(), text.size());
    std::ostringstream out;
    out << std::hex << digest.value();
    return out.str();
}

class NodeLock {
public:
    NodeLock(const fs::path& file, std::stop_token stop) {
        descriptor_ = ::open(file.c_str(), O_CREAT | O_CLOEXEC | O_RDWR, 0666);
        if (descriptor_ < 0) throw std::system_error(errno, std::generic_category(), "Open VDatum cache lock");
        try {
            while (::flock(descriptor_, LOCK_EX | LOCK_NB) != 0) {
                if (errno != EINTR && errno != EWOULDBLOCK) {
                    throw std::system_error(errno, std::generic_category(), "Lock VDatum cache");
                }
                if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
                std::unique_lock lock(waitMutex_);
                wake_.wait_for(lock, stop, std::chrono::milliseconds(20), [] { return false; });
            }
        } catch (...) {
            ::close(descriptor_);
            throw;
        }
    }
    ~NodeLock() { ::close(descriptor_); }
    NodeLock(const NodeLock&) = delete;
    NodeLock& operator=(const NodeLock&) = delete;

private:
    int descriptor_;
    std::mutex waitMutex_;
    std::condition_variable_any wake_;
};

} // namespace

VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north, bool tidal) {
    return vdatumLattice(zoom, west, south, east, north, tidal ? VerticalDatum::mllw() : VerticalDatum::egm2008());
}

VdatumLattice vdatumLattice(int zoom, double west, double south, double east, double north,
                           const VerticalDatum& frame) {
    VdatumLattice lattice;
    if (!(west >= -360 && west <= east && east <= 360 && south <= north &&
          std::isfinite(south) && std::isfinite(north))) return lattice;
    south = std::clamp(south, -90.0, 90.0);
    north = std::clamp(north, -90.0, 90.0);
    const int step = 1 << (13 - std::clamp(zoom, 1, 13));
    lattice.step = std::min(step, widestStep);
    lattice.geodetic = std::max(16, lattice.step);
    if (constexpr auto box = coverage();
        step > widestStep && west <= box.east && east >= box.west && south <= box.north && north >= box.south) {
        west = std::max(west, box.west);
        south = std::max(south, box.south);
        east = std::min(east, box.east);
        north = std::min(north, box.north);
    }
    lattice.frame = frame;
    lattice.tidal = tidalSurface(frame).has_value();
    lattice.west = floorTo(west, lattice.step);
    lattice.south = floorTo(south, lattice.step);
    lattice.east = std::max(ceilTo(east, lattice.step), lattice.west + lattice.step);
    lattice.north = std::max(ceilTo(north, lattice.step), lattice.south + lattice.step);
    return lattice;
}

VdatumSeparations::VdatumSeparations(fs::path directory, unsigned requests, VdatumTransport transport,
                                     VdatumCachePolicy policy, std::shared_ptr<ResourceManager> resources)
    : directory_(std::move(directory)), identity_(cacheIdentity(policy)), transport_(std::move(transport)),
      requests_(std::clamp(requests, 1U, 32U)), policy_(std::move(policy)),
      requestInterval_(policy_.requestInterval.value_or(std::chrono::milliseconds(transport_ ? 0 : 125))),
      resources_(std::move(resources)) {
    const auto validEpoch = [](const std::optional<double>& epoch) {
        return !epoch || (std::isfinite(*epoch) && *epoch >= 1900 && *epoch <= 2200);
    };
    if (policy_.modelVersion.empty() || !policy_.now || policy_.negativeLifetime <= std::chrono::seconds::zero() ||
        policy_.positiveLifetime <= std::chrono::seconds::zero() ||
        requestInterval_.count() < 0 || !validEpoch(policy_.sourceEpoch) || !validEpoch(policy_.targetEpoch)) {
        throw std::invalid_argument("Invalid VDatum cache policy");
    }
    directory_ /= identity_;
    if (!transport_) {
        transport_ = [directory = directory_](const std::string& url, std::stop_token stop) {
            return httpsAnswer(directory, url, stop);
        };
    }
}

bool VdatumSeparations::covers(const VdatumLattice& lattice) {
    const auto tidal = tidalSurface(lattice.frame);
    return lattice.tidal == tidal.has_value() &&
           (tidal || lattice.frame == VerticalDatum::egm2008() || lattice.frame == VerticalDatum::navd88()) &&
           lattice.step > 0 && lattice.geodetic >= lattice.step && lattice.geodetic <= widestApiStep &&
           (!lattice.tidal || lattice.step <= widestTidalStep) &&
           lattice.west < lattice.east && lattice.south < lattice.north &&
           lattice.west >= -360 * VdatumLattice::perDegree && lattice.east <= 360 * VdatumLattice::perDegree &&
           lattice.south >= -90 * VdatumLattice::perDegree && lattice.north <= 90 * VdatumLattice::perDegree &&
           ((std::int64_t(lattice.east) - lattice.west) / lattice.step + 2) *
               ((std::int64_t(lattice.north) - lattice.south) / lattice.step + 2) <= maximumLatticeNodes &&
           std::ranges::any_of(regions, [&](const Region& region) {
        return degrees(lattice.west) <= region.east && degrees(lattice.east) >= region.west &&
               degrees(lattice.south) <= region.north && degrees(lattice.north) >= region.south;
    });
}

DatumTransformResult VdatumSeparations::transform(const DatumTransformRequest& requestInfo) const {
    using datum_detail::failure;
    auto input = requestInfo;
    if (!input.sourceEpoch) input.sourceEpoch = policy_.sourceEpoch;
    if (!input.destinationEpoch) input.destinationEpoch = policy_.targetEpoch;
    if (auto result = datum_detail::initialResult(input)) return std::move(*result);
    const auto supportedFrame = [](std::string_view frame) {
        constexpr std::array supported{
            "NAD27", "NAD83_1986", "NAD83_2011", "NAD83_NSRS2007", "NAD83_MARP00", "NAD83_PACP00",
            "WGS84_TRANSIT", "WGS84_G730", "WGS84_G873", "WGS84_G1150", "WGS84_G1674", "WGS84_G1762",
            "WGS84_G2139", "WGS84_G2296", "ITRF2000", "ITRF2005", "ITRF2008", "ITRF2014", "ITRF2020",
            "IGS00", "IGS05", "IGS08", "IGS14", "IGS20",
        };
        return std::ranges::find(supported, frame) != supported.end();
    };
    const auto verticalFrame = [&](const VerticalDatum& datum) -> std::string_view {
        if (const auto tide = tidalSurface(datum)) return surfaceName(*tide);
        if (datum == VerticalDatum::navd88()) return "NAVD88";
        if (datum == VerticalDatum::egm96()) return "EGM1996";
        if (datum == VerticalDatum::egm2008()) return "EGM2008";
        if (datum.id == "regional:NOAA:CRD") return "CRD";
        if (datum.id == "regional:NOAA:PRVD02") return "PRVD02";
        constexpr std::string_view ellipsoid = "ellipsoid:";
        const std::string_view id(datum.id);
        if (id.starts_with(ellipsoid) && supportedFrame(id.substr(ellipsoid.size()))) return id.substr(ellipsoid.size());
        return {};
    };
    const auto source = verticalFrame(input.source);
    const auto target = verticalFrame(input.destination);
    if (source.empty() || target.empty()) {
        return failure(DatumAvailability::unsupportedPair, "NOAA VDatum does not declare one of these vertical frames");
    }
    if (!supportedFrame(input.horizontalFrame)) {
        return failure(DatumAvailability::incompatibleFrame, "NOAA VDatum requires a named horizontal reference frame");
    }
    if ((input.sourceEpoch && (*input.sourceEpoch < 1900 || *input.sourceEpoch > 2200)) ||
        (input.destinationEpoch && (*input.destinationEpoch < 1900 || *input.destinationEpoch > 2200))) {
        return failure(DatumAvailability::incompatibleEpoch, "NOAA VDatum coordinate epochs must be within 1900–2200");
    }
    constexpr std::string_view license = "https://vdatum.noaa.gov/runapp_agreement.php";
    if (input.permitsLicense && !input.permitsLicense(license)) {
        return failure(DatumAvailability::licenseRestricted, "The request excludes the NOAA VDatum terms");
    }
    const auto longitude = std::remainder(input.longitude, 360.0);
    auto result = failure(DatumAvailability::outsideCoverage, "This location is outside the configured NOAA VDatum regions");
    const auto now = [&] {
        return std::chrono::duration_cast<std::chrono::seconds>(policy_.now().time_since_epoch()).count();
    };
    const auto decode = [&](const Region& region, const std::string& body) {
        CPLJSONDocument document;
        if (!document.LoadMemory(body)) return failure(DatumAvailability::providerError, "Malformed NOAA VDatum response");
        const auto json = document.GetRoot();
        const auto value = [&](const char* name) { return number(json.GetObj(name).ToString()); };
        if (const auto error = json.GetObj("errorCode"); error.IsValid()) {
            if (value("errorCode") == 412) {
                return failure(DatumAvailability::outsideCoverage, "NOAA VDatum does not serve this pair at this location");
            }
            return failure(DatumAvailability::providerError, "NOAA VDatum service returned an error");
        }
        const auto height = parse(json.GetObj("t_z").ToString());
        if (!height) return failure(DatumAvailability::providerError, "NOAA VDatum returned no numeric height");
        if (!std::isfinite(*height) || *height == -999999) {
            return failure(DatumAvailability::outsideCoverage, "NOAA VDatum has no model sample at this point");
        }
        if (json.GetString("t_v_frame") != target || json.GetString("s_v_frame") != source ||
            json.GetString("t_h_frame") != input.horizontalFrame || json.GetString("s_h_frame") != input.horizontalFrame ||
            json.GetString("t_v_unit") != "m" || json.GetString("t_v_elevation") != "height") {
            return failure(DatumAvailability::providerError, "NOAA VDatum returned a different frame or unit");
        }
        const auto uncertainty = value("uncertainty");
        if (std::abs(*height) > 200 || (std::isfinite(uncertainty) && (uncertainty < 0 || uncertainty > 100))) {
            return failure(DatumAvailability::providerError, "NOAA VDatum returned an implausible height or uncertainty");
        }
        DatumTransformResult found;
        found.availability = DatumAvailability::available;
        found.separation = DatumSeparation{*height, uncertainty, false};
        found.provider = "NOAA VDatum";
        found.modelVersion = json.GetString("modelVersion", policy_.modelVersion == "web" ? "" : policy_.modelVersion);
        if (const auto epoch = value("epoch_in"); std::isfinite(epoch) && epoch > 0) found.sourceEpoch = epoch;
        if (const auto epoch = value("epoch_out"); std::isfinite(epoch) && epoch > 0) found.destinationEpoch = epoch;
        found.coverage = DatumArea{region.west, region.south, region.east, region.north};
        found.interpolation = DatumInterpolation::model;
        found.provenance = "https://vdatum.noaa.gov/docs/services.html#" + std::string(region.name);
        found.license = license;
        return found;
    };
    for (const auto& region : regions) {
        if (!region.contains(longitude, input.latitude)) continue;
        if (input.stop.stop_requested()) return failure(DatumAvailability::cancelled, "Transformation cancelled");
        const auto geoid = [](std::string_view frame) -> std::string_view {
            if (frame == "EGM2008") return "egm2008";
            if (frame == "EGM1996") return "egm1996";
            return "geoid18";
        };
        std::ostringstream url;
        url.imbue(std::locale::classic());
        url << std::setprecision(std::numeric_limits<double>::max_digits10)
            << "https://vdatum.noaa.gov/vdatumweb/api/convert?s_x=" << longitude << "&s_y=" << input.latitude
            << "&s_z=0&region=" << region.name << "&s_h_frame=" << input.horizontalFrame
            << "&s_coor=geo&s_v_frame=" << source << "&s_v_unit=m&s_v_elevation=height&s_v_geoid=" << geoid(source)
            << "&t_h_frame=" << input.horizontalFrame << "&t_coor=geo&t_v_frame=" << target
            << "&t_v_unit=m&t_v_elevation=height&t_v_geoid=" << geoid(target);
        if (input.sourceEpoch) url << "&epoch_in=" << *input.sourceEpoch;
        if (input.destinationEpoch) url << "&epoch_out=" << *input.destinationEpoch;
        const auto key = url.str();
        Xxh64 digest;
        digest.add(key.data(), key.size());
        std::ostringstream filename;
        filename << std::hex << digest.value();
        const auto path = directory_ / "points" / filename.str().substr(0, 2) / filename.str();
        constexpr std::size_t maximumBody = 32768;
        const auto cached = [&]() -> std::optional<DatumTransformResult> {
            std::error_code error;
            if (!fs::is_regular_file(path, error)) return std::nullopt;
            std::vector<std::uint8_t> bytes;
            try {
                bytes = readWholeFile(path, maximumBody + key.size() + 40);
            } catch (const std::runtime_error&) {
                return std::nullopt;
            }
            const std::string_view record(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            const auto newline = record.find('\n');
            if (newline == std::string_view::npos) return std::nullopt;
            const auto recorded = number(record.substr(0, newline));
            const auto contents = record.substr(newline + 1);
            if (!std::isfinite(recorded) || recorded < 0 || recorded > now() + 86400 ||
                !contents.starts_with(key) || contents.size() <= key.size() || contents[key.size()] != '\n') return std::nullopt;
            auto found = decode(region, std::string(contents.substr(key.size() + 1)));
            const auto lifetime = found.available() ? policy_.positiveLifetime : policy_.negativeLifetime;
            if (found.availability == DatumAvailability::providerError ||
                now() - recorded >= lifetime.count()) return std::nullopt;
            markCacheEntryUsed(path);
            relief_profile::count(relief_profile::Counter::vdatumDiskHits);
            return found;
        };
        try {
            ResourceReservation temporary;
            if (resources_) {
                auto charge = resources_->tryReserve(ResourceKind::preparation, 4 * maximumBody, Priority::visibleRelief);
                if (!charge) return failure(DatumAvailability::providerError, "Resource budget cannot hold a VDatum response");
                temporary = std::move(*charge);
            }
            auto answer = cached();
            if (!answer && input.allowNetwork) {
                fs::create_directories(directory_ / "locks");
                const NodeLock claim(directory_ / "locks" / ("point-" + std::to_string(digest.value() % 256)), input.stop);
                answer = cached();
                if (!answer) {
                    const auto body = request(key, input.stop);
                    if (body.size() > maximumBody) return failure(DatumAvailability::providerError, "NOAA VDatum response is oversized");
                    answer = decode(region, body);
                    if (answer->availability != DatumAvailability::providerError) {
                        const auto encoded = std::to_string(now()) + '\n' + key + '\n' + body;
                        try {
                            publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size())});
                        } catch (const std::system_error&) {
                            // A cache write failure does not invalidate the provider's reply.
                        }
                    }
                }
            }
            if (!answer) {
                if (result.availability != DatumAvailability::accuracyUnavailable) {
                    result = failure(DatumAvailability::offlineMiss, "No cached NOAA VDatum model sample at this point");
                }
                continue;
            }
            if (answer->availability == DatumAvailability::providerError) return std::move(*answer);
            auto checked = datum_detail::checkResult(input, std::move(*answer));
            if (checked.available() || checked.availability == DatumAvailability::cancelled) return checked;
            result = std::move(checked);
        } catch (const std::exception& error) {
            if (input.stop.stop_requested()) return failure(DatumAvailability::cancelled, "Transformation cancelled");
            return failure(DatumAvailability::providerError, error.what());
        }
    }
    return result;
}

std::optional<VerticalDatumModel> VdatumSeparations::stored(const VdatumLattice& lattice) {
    const std::lock_guard lock(mutex_);
    const auto asOf = policy_.now();
    if (answers_.size() > maximumMemorySamples) answers_.clear();
    if (!missing(lattice, asOf).empty()) return std::nullopt;
    return model(lattice, asOf);
}

VerticalDatumModel VdatumSeparations::partial(const VdatumLattice& lattice) {
    const std::lock_guard lock(mutex_);
    const auto asOf = policy_.now();
    if (answers_.size() > maximumMemorySamples) answers_.clear();
    (void)missing(lattice, asOf);
    return model(lattice, asOf);
}

VerticalDatumModel VdatumSeparations::fetch(const VdatumLattice& lattice, std::stop_token stop) {
    // A fetch can take longer than the cache lifetime. Keep nodes valid for
    // this operation if they were still fresh when it started or arrived later.
    const auto asOf = policy_.now();
    // Land nodes ask one more ring at a time until they meet water.
    for (;;) {
        if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
        std::vector<Key> wanted;
        {
            const std::lock_guard lock(mutex_);
            wanted = missing(lattice, asOf);
            if (wanted.empty()) {
                auto complete = model(lattice, asOf);
                if (answers_.size() > maximumMemorySamples) answers_.clear();
                return complete;
            }
        }
        ask(wanted, asOf, stop);
    }
}

bool VdatumSeparations::valid(const Answer& answer, Timestamp asOf) const {
    const auto lifetime = std::isfinite(answer.zero) ? policy_.positiveLifetime : policy_.negativeLifetime;
    return asOf - answer.observed < lifetime;
}

bool VdatumSeparations::known(Surface surface, int column, int row, Timestamp asOf) {
    if (!reachable(surface, column, row)) return true;
    const Key key{surface, column, row};
    if (const auto node = answers_.find(key); node != answers_.end() && valid(node->second, asOf)) return true;
    if (auto answer = read(key, asOf)) {
        remember(key, std::move(*answer));
        relief_profile::count(relief_profile::Counter::vdatumDiskHits);
        return true;
    }
    return false;
}

const VdatumSeparations::Answer* VdatumSeparations::water(Surface surface, int column, int row, Timestamp asOf) const {
    const auto found = answers_.find({surface, column, row});
    return found != answers_.end() && valid(found->second, asOf) && std::isfinite(found->second.zero) ? &found->second : nullptr;
}

void VdatumSeparations::ask(const std::vector<Key>& wanted, Timestamp asOf, std::stop_token stop) {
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
                    try {
                        resolve(wanted[index], asOf, failed.get_token());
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

fs::path VdatumSeparations::file(const Key& key) const {
    const auto& [surface, column, row] = key;
    const auto block = std::to_string(floorStep(column, 32) / 32) + '_' +
                       std::to_string(floorStep(row, 32) / 32);
    return directory_ / surfaceName(surface) / block / (std::to_string(column) + '_' + std::to_string(row));
}

std::optional<VdatumSeparations::Answer> VdatumSeparations::read(const Key& key, Timestamp asOf) const {
    std::ifstream input(file(key));
    input.imbue(std::locale::classic());
    std::string region, pivot, zero, spread;
    std::int64_t observed{};
    if (!(input >> region >> pivot >> zero >> spread >> observed)) return std::nullopt;
    const auto latest = std::chrono::duration_cast<std::chrono::seconds>(policy_.now().time_since_epoch()).count();
    if (observed < 0 || observed > latest + std::chrono::seconds(std::chrono::days(1)).count()) return std::nullopt;
    const auto height = parse(zero), uncertainty = parse(spread);
    if (!height || !uncertainty || std::abs(*height) > 100 ||
        (std::isfinite(*uncertainty) && (*uncertainty < 0 || *uncertainty > 100))) return std::nullopt;
    if (region != "-") {
        const auto source = std::ranges::find_if(regions, [&](const auto& entry) { return region == entry.name; });
        if (source == regions.end() || pivot != source->pivot) return std::nullopt;
    } else if (std::isfinite(*height) || pivot != "-") {
        return std::nullopt;
    }
    auto answer = Answer{*height, *uncertainty, std::move(region), std::move(pivot),
                         std::chrono::system_clock::time_point(std::chrono::seconds(observed))};
    if (!valid(answer, asOf)) return std::nullopt;
    markCacheEntryUsed(file(key));
    return answer;
}

void VdatumSeparations::resolve(const Key& key, Timestamp asOf, std::stop_token stop) {
    const auto& [surface, column, row] = key;
    const auto stripe = (static_cast<unsigned>(column) * 31U + static_cast<unsigned>(row) * 17U +
                         static_cast<unsigned>(surface)) % 256;
    fs::create_directories(directory_ / "locks");
    const NodeLock claim(directory_ / "locks" / std::to_string(stripe), stop);
    {
        const std::lock_guard lock(mutex_);
        if (known(surface, column, row, asOf)) {
            relief_profile::count(relief_profile::Counter::vdatumRequestsAvoided);
            return;
        }
    }
    const auto answer = query(surface, column, row, stop);
    record(key, answer);
}

std::vector<VdatumSeparations::Key> VdatumSeparations::missing(const VdatumLattice& lattice, Timestamp asOf) {
    if (!covers(lattice)) return {};
    std::set<Key> result;
    const auto want = [&](Surface surface, int column, int row) {
        if (!known(surface, column, row, asOf)) result.emplace(surface, column, row);
    };
    const int geodetic = lattice.geodetic;
    for (int row = floorStep(lattice.south, geodetic); row <= lattice.north + geodetic - 1; row += geodetic) {
        for (int column = floorStep(lattice.west, geodetic); column <= lattice.east + geodetic - 1;
             column += geodetic) {
            want(Surface::egm2008, column, row);
        }
    }
    const auto surface = tidalSurface(lattice.frame);
    if (!surface || lattice.step > widestTidalStep) return {result.begin(), result.end()};
    for (int row = lattice.south; row <= lattice.north; row += lattice.step) {
        for (int column = lattice.west; column <= lattice.east; column += lattice.step) {
            if (!known(*surface, column, row, asOf)) {
                want(*surface, column, row);
                continue;
            }
            // Only existing MLLW visualization has a documented inland continuation policy.
            for (int distance = 1; *surface == Surface::mllw && !water(*surface, column, row, asOf) &&
                 distance <= ringsFor(lattice); ++distance) {
                bool complete = true, wet = false;
                ring(column, row, lattice.step, distance, [&](int c, int r) {
                    complete &= known(*surface, c, r, asOf);
                    wet |= water(*surface, c, r, asOf) != nullptr;
                    want(*surface, c, r);
                });
                if (!complete || wet) break;
            }
        }
    }
    return {result.begin(), result.end()};
}

VdatumSeparations::Answer VdatumSeparations::query(Surface surface, int column, int row, std::stop_token stop) {
    std::optional<Answer> absent;
    for (const auto& region : regions) {
        if (!region.contains(degrees(column), degrees(row), margin(surface))) continue;
        if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
        const auto body = request(requestUrl(surface, region, column, row, policy_), stop);
        // A point outside the region, or a frame it does not serve.
        if (const auto errorCode = field(body, "errorCode")) {
            if (number(*errorCode) == 412) continue; // The region did not serve this conversion.
            throw std::runtime_error("VDatum service error in region " + std::string(region.name));
        }
        const auto height = field(body, "t_z");
        if (!height) throw std::runtime_error(std::string("VDatum gave no height in region ") + region.name);
        const auto zero = parse(*height);
        if (!zero) throw std::runtime_error("VDatum gave a malformed height in region " + std::string(region.name));
        // VDatum answers -999999 outside its tidal model, mostly on land.
        if (!std::isfinite(*zero) || std::abs(*zero) > 100) {
            absent = Answer{nan, nan, region.name, region.pivot, policy_.now()};
            continue;
        }
        const auto uncertainty = number(field(body, "uncertainty").value_or(""));
        if (std::isfinite(uncertainty) && (uncertainty < 0 || uncertainty > 100)) {
            throw std::runtime_error("VDatum gave an invalid uncertainty in region " + std::string(region.name));
        }
        return {*zero, uncertainty, region.name, region.pivot, policy_.now()};
    }
    return absent.value_or(Answer{nan, nan, "-", "-", policy_.now()});
}

std::string VdatumSeparations::request(const std::string& url, std::stop_token stop) const {
    using Clock = std::chrono::steady_clock;
    std::unique_lock lock(requestMutex_);
    while (!stop.stop_requested()) {
        if (activeRequests_ == requests_) {
            requestChanged_.wait(lock, stop, [&] { return activeRequests_ < requests_; });
            continue;
        }
        if (const auto deadline = nextRequest_; Clock::now() < deadline) {
            requestChanged_.wait_until(lock, stop, deadline, [&] { return Clock::now() >= nextRequest_; });
            continue;
        }
        break;
    }
    if (stop.stop_requested()) throw std::runtime_error("VDatum request canceled");
    ++activeRequests_;
    nextRequest_ = Clock::now() + requestInterval_;
    lock.unlock();
    const auto release = [&](const void*) {
        const std::lock_guard guard(requestMutex_);
        --activeRequests_;
        requestChanged_.notify_all();
    };
    const std::unique_ptr<const void, decltype(release)> lease(this, release);
    relief_profile::count(relief_profile::Counter::vdatumRequests);
    return transport_(url, stop);
}

void VdatumSeparations::record(const Key& key, const Answer& answer) {
    const auto path = file(key);
    fs::create_directories(path.parent_path());
    std::ostringstream line;
    line.imbue(std::locale::classic());
    line << answer.region << ' ' << answer.pivot << ' '
         << std::setprecision(std::numeric_limits<double>::max_digits10);
    write(line, answer.zero);
    line << ' ';
    write(line, answer.uncertainty);
    line << ' ' << std::chrono::duration_cast<std::chrono::seconds>(answer.observed.time_since_epoch()).count()
         << '\n';
    const auto encoded = line.str();
    publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(encoded.data()), encoded.size())});
    const std::lock_guard lock(mutex_);
    remember(key, answer);
}

void VdatumSeparations::remember(const Key& key, Answer answer) {
    if (const auto existing = answers_.find(key); existing != answers_.end()) {
        static_cast<Answer&>(existing->second) = std::move(answer);
        return;
    }
    ResourceReservation charge;
    if (resources_) {
        // A std::map node plus its links. Region and pivot names are short.
        const auto bytes = sizeof(decltype(answers_)::value_type) + 4 * sizeof(void*) +
                           answer.region.capacity() + answer.pivot.capacity();
        auto reserved = resources_->tryReserve(ResourceKind::datum, bytes, Priority::visibleRelief);
        if (!reserved) {
            answers_.clear(); // Disk remains available for the currently visible tile.
            throw std::runtime_error("Resource budget cannot hold more VDatum samples");
        }
        charge = std::move(*reserved);
    }
    answers_.emplace(key, CachedAnswer{std::move(answer), std::move(charge)});
}

VerticalDatumModel VdatumSeparations::model(const VdatumLattice& lattice, Timestamp asOf) const {
    if (!covers(lattice)) return {};
    const auto tidal = tidalSurface(lattice.frame);
    const int geodetic = lattice.geodetic;
    const auto find = [&](Surface surface, int column, int row) -> const Answer* {
        const auto answer = answers_.find({surface, column, row});
        return answer != answers_.end() && valid(answer->second, asOf) ? &answer->second : nullptr;
    };
    std::vector<SeparationGrid> grids;
    for (std::size_t at = 0; at < regions.size(); ++at) {
        const auto& region = regions[at];
        const auto zero = [&](Surface surface, int column, int row) -> std::pair<double, double> {
            const auto* answer = find(surface, column, row);
            if (!answer || answer->region != region.name || answer->pivot != region.pivot ||
                !std::isfinite(answer->zero)) return {nan, nan};
            return {answer->zero, answer->uncertainty};
        };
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
        struct Tide { double zero, uncertainty; bool continued; };
        const auto tide = [&](int column, int row) -> Tide {
            if (const auto [value, spread] = zero(*tidal, column, row); std::isfinite(value)) {
                return {value, spread, false};
            }
            if (*tidal != Surface::mllw) return {nan, nan, false};
            const auto* node = find(Surface::mllw, column, row);
            // A missing answer or a water answer from another region is
            // unavailable, not an inland node suitable for continuation.
            if (!node || std::isfinite(node->zero) || !region.contains(degrees(column), degrees(row))) {
                return {nan, nan, false};
            }
            for (int distance = 1; distance <= ringsFor(lattice); ++distance) {
                double sum = 0, spread = 0;
                int count = 0;
                bool complete = true;
                ring(column, row, lattice.step, distance, [&](int c, int r) {
                    if (region.contains(degrees(c), degrees(r)) && !find(Surface::mllw, c, r)) complete = false;
                    const auto [value, uncertainty] = zero(Surface::mllw, c, r);
                    if (!std::isfinite(value)) return;
                    sum += value;
                    spread = std::isnan(uncertainty) || std::isnan(spread) ? nan : std::max(spread, uncertainty);
                    ++count;
                });
                if (!complete) break;
                if (count > 0) return {sum / count, spread + continuationUncertainty * distance, true};
            }
            return {nan, nan, false};
        };
        SeparationGrid grid;
        grid.name = "vdatum:" + std::to_string(at) + ':' + std::to_string(lattice.step) + ':' +
                    std::to_string(lattice.west) + ':' + std::to_string(lattice.south) + ':' +
                    std::to_string(lattice.east) + ':' + std::to_string(lattice.north);
        grid.provenance = identity_ + ':' + region.name;
        grid.provider = "NOAA VDatum";
        if (policy_.modelVersion != "web") grid.modelVersion = policy_.modelVersion;
        grid.license = "https://vdatum.noaa.gov/runapp_agreement.php";
        grid.nodeInterpolation = DatumInterpolation::model;
        grid.pivot = {region.pivot};
        grid.west = degrees(lattice.west);
        grid.south = degrees(lattice.south);
        grid.east = degrees(lattice.east);
        grid.north = degrees(lattice.north);
        grid.columns = (lattice.east - lattice.west) / lattice.step + 1;
        grid.rows = (lattice.north - lattice.south) / lattice.step + 1;
        grid.surfaces.push_back({VerticalDatum::egm2008(), {}, {}, {}});
        if (tidal) grid.surfaces.push_back({lattice.frame, {}, {}, {}});
        bool any = false;
        for (int row = lattice.north; row >= lattice.south; row -= lattice.step) {
            for (int column = lattice.west; column <= lattice.east; column += lattice.step) {
                const auto [height, spread] = geoid(column, row);
                grid.surfaces[0].zero.push_back(static_cast<float>(height));
                grid.surfaces[0].uncertainty.push_back(static_cast<float>(spread));
                any |= std::isfinite(height);
                if (!tidal) continue;
                const auto [value, uncertainty, continued] = tide(column, row);
                grid.surfaces[1].zero.push_back(static_cast<float>(value));
                grid.surfaces[1].uncertainty.push_back(static_cast<float>(uncertainty));
                grid.surfaces[1].continued.push_back(continued ? 1 : 0);
                any |= std::isfinite(value);
            }
        }
        if (any) grids.push_back(std::move(grid));
    }
    return VerticalDatumModel(std::move(grids), resources_, DatumProviderTier::persistentCache);
}

} // namespace chart
