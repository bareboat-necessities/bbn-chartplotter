#include <chart_api/chart/tools/profile.hpp>
#include <chart_api/chart/language.hpp>
#include <chrono>
#include <format>
#include <fstream>
#include <cstdlib>
#include <cmath>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include <cerrno>
#endif
namespace chart::app::setup {
std::string utf8(const fs::path &p) {
    auto s = p.u8string();
    return {reinterpret_cast<const char *>(s.data()), s.size()};
}
fs::path path(std::string_view s) {
    return std::u8string_view(reinterpret_cast<const char8_t *>(s.data()), s.size());
}
fs::path defaultFile() {
    fs::path base;
#ifdef _WIN32
    if (auto v = _wgetenv(L"APPDATA"))
        base = v;
#else
    if (auto v = getenv("XDG_CONFIG_HOME"); v && fs::path(v).is_absolute())
        base = v;
    else if (auto home = getenv("HOME"); home && *home)
        base = fs::path(home) / ".config";
#endif
    if (base.empty())
        throw std::runtime_error("No configuration directory. Use --config FILE");
    return base / "bbn-chartplotter" / "config.json";
}
Profile::Profile()
    : data({{"schemaVersion", 1},
            {"setup", {{"completed", false}, {"wizardVersion", 1}, {"step", 0}}},
            {"appearance", {{"language", "auto"}}},
            {"units", {{"depth", "m"}, {"dimensions", "m"}, {"distance", "nm"}, {"speed", "kn"}, {"temperature", "C"}}},
            {"vessel", Json::object()},
            {"routing", Json::object()},
            {"network", {{"mode", "packs-only"}}},
            {"storage", Json::object()},
            {"startup", Json::object()}}) {}
static std::optional<double> number(const Json &j, const char *k, bool signedValue = false) {
    if (!j.contains(k) || j[k].is_null())
        return {};
    double v = j.at(k).get<double>();
    if (!std::isfinite(v) || (!signedValue && v < 0))
        throw std::invalid_argument(k);
    return v;
}
api::Vessel Profile::vessel() const {
    auto &j = data.at("vessel");
    return {number(j, "lengthMeters"),
            number(j, "beamMeters"),
            number(j, "antennaForwardMeters", true),
            number(j, "antennaStarboardMeters", true),
            number(j, "draftMeters"),
            number(j, "airDraftMeters"),
            number(j, "antennaElevationMeters", true)};
}
#ifdef CHART_API_CHART_QUERIES
api::RoutingProfile Profile::routing() const {
    auto v = vessel();
    auto &r = data.at("routing");
    api::RoutingProfile p;
    p.lengthMeters = v.lengthMeters;
    p.beamMeters = v.beamMeters;
    p.draftMeters = v.draftMeters;
    p.airDraftMeters = v.airDraftMeters;
    if (auto x = number(r, "underKeelClearanceMeters"))
        p.minimumUnderKeelClearanceMeters = *x;
    if (auto x = number(r, "overheadClearanceMeters"))
        p.minimumOverheadClearanceMeters = *x;
    p.cruisingSpeedKnots = number(r, "cruisingSpeedKnots");
    return p;
}
#endif
Profile Profile::read(const fs::path &file) {
    Profile p;
    p.file = file;
    auto tmp = file;
    tmp += ".tmp";
    auto source = fs::exists(file) ? file : tmp;
    if (!fs::exists(source))
        return p;
    std::ifstream in(source, std::ios::binary);
    if (!in)
        throw std::runtime_error("Cannot read " + utf8(source));
    auto j = Json::parse(in, nullptr, false);
    if (j.is_discarded() && source == tmp)
        return p;
    auto version = j.find("schemaVersion");
    if (!j.is_object() || (version != j.end() && (!version->is_number_integer() || *version != 1)))
        throw std::runtime_error("Invalid or unsupported BBN profile");
    // Version 1 accepts earlier partial profiles. Preserve unrecognised fields.
    p.data.merge_patch(j);
    for (auto key : {"setup", "appearance", "units", "vessel", "routing", "network", "storage", "startup"})
        if (!p.data.contains(key) || !p.data.at(key).is_object())
            throw std::runtime_error("Invalid BBN profile section");
    auto mode = p.data.at("network").value("mode", Json());
    if (mode != "offline" && mode != "packs-only" && mode != "online")
        throw std::runtime_error("Invalid network policy");
    p.vessel();
    return p;
}
namespace {
// Serialize publication across processes. A second writer must never
// truncate a staging file that the first writer is about to publish.
struct SaveLock {
#ifdef _WIN32
    HANDLE handle;
    explicit SaveLock(const fs::path &file) {
        auto lock = file;
        lock += ".lock";
        handle = CreateFileW(lock.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            throw std::system_error(GetLastError(), std::system_category(), "Lock profile");
    }
    ~SaveLock() { CloseHandle(handle); }
#else
    int directory;
    explicit SaveLock(const fs::path &file) {
        directory = open(fs::absolute(file).parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (directory < 0)
            throw std::system_error(errno, std::generic_category(), "Open profile directory");
        if (flock(directory, LOCK_EX) != 0) {
            int error = errno;
            close(directory);
            throw std::system_error(error, std::generic_category(), "Lock profile directory");
        }
    }
    ~SaveLock() { close(directory); }
#endif
    SaveLock(const SaveLock &) = delete;
    SaveLock &operator=(const SaveLock &) = delete;
};
void publish(const fs::path &from, const fs::path &to) {
#ifdef _WIN32
    if (!MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::system_error(GetLastError(), std::system_category(), "Save profile");
#else
    fs::rename(from, to);
#endif
}
} // namespace
void Profile::save(const fs::path &file) const {
    fs::create_directories(fs::absolute(file).parent_path());
    auto bytes = data.dump(2) + "\n";
    SaveLock lock(file);
    // The .tmp file may be the only valid copy after an interrupted
    // first save. Replace it only with a completely written profile.
    auto stage = file;
    stage += ".writing";
#ifdef _WIN32
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(stage, std::ios::binary);
    out << bytes;
    out.close();
#else
    int fd = open(stage.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        throw std::system_error(errno, std::generic_category(), "Create profile");
    bool ok = write(fd, bytes.data(), bytes.size()) == ssize_t(bytes.size()) && fsync(fd) == 0;
    if (close(fd) || !ok)
        throw std::runtime_error("Cannot write profile");
#endif
    if (!fs::exists(file)) {
        auto recovery = file;
        recovery += ".tmp";
        publish(stage, recovery);
        stage = recovery;
    }
    publish(stage, file);
#ifndef _WIN32
    if (fsync(lock.directory) != 0)
        throw std::system_error(errno, std::generic_category(), "Profile replaced but directory sync failed");
#endif
}
namespace {
// FNV-1a. This recognizes a text again. It does not protect anything.
std::string fingerprint(std::string_view text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text)
        hash = (hash ^ c) * 1099511628211ULL;
    return std::format("{:016x}", hash);
}
} // namespace
bool Profile::acceptedNoaa(std::string_view terms) const {
    const auto agreements = data.find("agreements");
    if (terms.empty() || agreements == data.end() || !agreements->is_object())
        return false;
    const auto noaa = agreements->find("noaa");
    if (noaa == agreements->end() || !noaa->is_object())
        return false;
    const auto accepted = noaa->find("terms");
    return accepted != noaa->end() && *accepted == fingerprint(terms);
}
void Profile::acceptNoaa(std::string_view terms) {
    if (terms.empty())
        return;
    const auto today = std::chrono::floor<std::chrono::days>(std::chrono::system_clock::now());
    auto &agreements = data["agreements"];
    if (!agreements.is_object())
        agreements = Json::object();
    agreements["noaa"] = {{"terms", fingerprint(terms)}, {"accepted", std::format("{:%F}", today)}};
}
void Profile::rememberNoaa(const fs::path &file, std::string_view terms) {
    auto saved = read(file);
    saved.acceptNoaa(terms);
    saved.save(file);
}
void Profile::apply(api::JobRequest &job, Overrides flags) const {
    auto &c = job.configuration;
    if (!flags.language) {
        ui::selectLanguage(data.at("appearance").at("language").get<std::string>());
        c.portrayal.language = s101Language(ui::language());
    }
    if (!flags.network) {
        auto mode = data.at("network").at("mode");
        c.network.offline = mode == "offline";
        c.network.packsOnly = mode == "packs-only";
    }
    if (!flags.directory)
        c.storage.packDirectory = path(data.at("storage").value("packDirectory", ""));
    if (!flags.depth) {
        auto depth = data.at("units").at("depth");
        c.display.soundingUnits = depth == "ft"        ? api::Units::feet
                                  : depth == "fathoms" ? api::Units::fathoms
                                                       : api::Units::metres;
    }
    if (!c.charts.view && !c.charts.area && c.charts.localInputs.empty() && c.charts.noaaCells.empty() &&
        c.charts.remoteCells.empty()) {
        auto &loc = data.at("startup");
        auto x = number(loc, "longitude", true), y = number(loc, "latitude", true);
        if (x && y && std::abs(*x) <= 180 && std::abs(*y) <= 85)
            c.charts.view = api::GeoBounds{std::max(-180., *x - .2), *y - .15, std::min(180., *x + .2), *y + .15};
        else if (loc.value("world", false))
            c.charts.view = api::GeoBounds{-179.99, -80, 179.99, 80};
    }
}
bool interactive(const api::JobRequest &r) {
    // Import-only modifiers also belong to the headless parser. Let it diagnose a
    // missing command before setup can open a window or access a user profile.
    if (r.cm93Offsets || r.wrapBasemapAntimeridian || r.worldResolution)
        return false;
    return !(r.help || r.frames || !r.snapshot.empty() || r.overlayBenchmark || r.prepareOnly ||
             r.prepareCached || r.prepareCachedRelief || !r.prepareCellList.empty() || r.prepareBasemap ||
             r.basemapStatus || r.basemapInstall || !r.basemapImport.empty() || r.prepareRelief || r.prepareCatalogue ||
             r.downloadBrazilRasterSnapshot || r.listChartProviders || r.pruneCache || r.hydroTides ||
             r.hydroCurrents || r.reliefCommand || !r.downloadProviders.empty() || r.downloadRadius ||
             !r.brazilRasterDirectory.empty() || !r.cm93Directory.empty());
}
fs::path directory(const api::EngineOptions &c) {
    auto &s = c.storage;
    return s.packDirectory.empty() ? (s.cacheDirectory.empty() ? defaultCacheDirectory() : s.cacheDirectory) / "packs"
                                   : s.packDirectory;
}
double offset(double d, bool positive, std::optional<double> span) {
    return (positive ? 1 : -1) * (span ? *span / 2 - d : d);
}
bool outside(const api::Vessel &v) {
    return (v.lengthMeters && v.antennaForwardMeters && std::abs(*v.antennaForwardMeters) > *v.lengthMeters / 2) ||
           (v.beamMeters && v.antennaStarboardMeters && std::abs(*v.antennaStarboardMeters) > *v.beamMeters / 2);
}
} // namespace chart::app::setup
