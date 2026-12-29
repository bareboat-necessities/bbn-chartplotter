// Exercise the production pack manager and curl transfer loop on loopback.
// The linker wraps only this executable. No production URL override is needed.
#include "pack_fixture.hpp"
#include "packs/session.hpp"
#include <curl/curl.h>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <mutex>
#include <sys/resource.h>

namespace {
using namespace std::chrono_literals;
using Stage = chart_api::chart::PackInstallStage;
std::string server;
std::atomic_bool stall{}, failWrite{}, hold{}, letGo{}, flushed{};
std::stop_source stop;

auto now() {
    // Same Linux monotonic clock as the Python server.
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void publish(const fs::path& work, chart_api::chart::PackRequest& request, std::string_view mode) {
    const auto path = work / "terrain.sqlite";
    fs::remove(path);
    {
        auto db = sqlite::open(path.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(), R"(
            PRAGMA application_id=0x42424e54;
            PRAGMA user_version=3;
            CREATE TABLE terrain_tiles(zoom INTEGER, x INTEGER, y INTEGER, generation TEXT);
            INSERT INTO terrain_tiles VALUES(0,0,0,'bbn-pack-v5');
        )");
    }
    const std::string runs = "0 0 0 0\n";
    Files files{{"normalized-terrain-v5/pack.sqlite3", readFile(path)},
                {"normalized-terrain-v5/runs.txt", runs}};
    // Whichever download finishes first must hit the asynchronous flush.
    if (mode == "disk" || mode == "recover" || mode == "flush" || mode == "again")
        files["large.bin"] = std::string(8 << 20, 'x');
    auto packs = json::array();
    for (int i = 0; i < 8; ++i) {
        auto parent = "osea-test-" + std::to_string(i);
        const bool base = mode == "basemap" && i == 7;
        auto id = base ? "world-shapes" : parent + "-3d";
        if (base) {
            files.clear();
            for (auto level : {"low", "medium", "high", "full"})
                files[std::string("basemap/prepared/") + level + "/mesh.sqlite"] = readFile(path);
        }
        files["tile.bin"] = noise(384 * 1024, i);
        Pack fixture("r1", files, 224 * 1024);
        expect(fixture.volumes.size() == 2, "Expected two volumes");
        auto& m = fixture.manifest;
        if (base)
            m.update({{"id", id}, {"type", "shapes"}, {"provider", "world"}});
        else
            m.update({{"id", id}, {"type", "terrain"}, {"provider", "osea"}, {"charts", parent},
                      {"terrain_schema", 3}, {"terrain_tiles", 1}, {"maximum_zoom", 0},
                      {"tiles_per_zoom", json::array({1})}, {"terrain_index_sha256", sha256(runs)}});
        for (int j = 0; j < 2; ++j) {
            auto name = id + ".bbnpak.00" + std::to_string(j + 1);
            m["volumes"][j]["name"] = name;
            writeFile(work / name, fixture.volumes[j]);
        }
        packs.push_back(m);
        request.ids.push_back(id);
    }
    request.ids.push_back(request.ids.front()); // A repeated selection is not another download.
    writeFile(work / "catalog.json", json{{"version", chart::packVersion}, {"packs", packs}}.dump());
}
} // namespace

extern "C" CURLMcode __real_curl_multi_add_handle(CURLM*, CURL*);
extern "C" CURLMcode __wrap_curl_multi_add_handle(CURLM* multi, CURL* easy) {
    char* original = nullptr;
    if (curl_easy_getinfo(easy, CURLINFO_EFFECTIVE_URL, &original) != CURLE_OK ||
        !original || !std::string_view(original).starts_with(origin)) return CURLM_BAD_EASY_HANDLE;
    auto url = server + fs::path(original).filename().string();
    if (curl_easy_setopt(easy, CURLOPT_URL, url.c_str()) ||
        curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http") ||
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L) ||
        curl_easy_setopt(easy, CURLOPT_PROXY, "")) return CURLM_BAD_EASY_HANDLE;
    return __real_curl_multi_add_handle(multi, easy);
}

// Keep one real installation in flight long enough to fill the bounded queue.
extern "C" int __real_syncfs(int);
extern "C" int __wrap_syncfs(int fd) {
    if (stall.exchange(false)) std::this_thread::sleep_for(950ms);
    if (hold.exchange(false)) {
        // A slow card with much left to write when the user cancels.
        stop.request_stop();
        for (int i = 0; i < 1000 && !letGo; ++i) std::this_thread::sleep_for(10ms);
        flushed = true;
    }
    if (failWrite.exchange(false)) {
        errno = EIO;
        return -1;
    }
    return __real_syncfs(fd);
}

int main(int argc, char** argv) try {
    expect(argc == 4, "Expected port, work directory and mode");
    server = "http://127.0.0.1:" + std::to_string(std::stoi(argv[1])) + "/";
    const fs::path work = argv[2];
    const std::string mode = argv[3];
    stall = mode == "stall";
    failWrite = mode == "disk";
    hold = mode == "flush";
    chart_api::packs::Session session{};
    session.directory = work / "packs";
    if (mode == "serial") session.transferLimit = 1;
    chart_api::chart::PackRequest request;
    request.action = chart_api::chart::PackAction::install;
    publish(work, request, mode);

    // Retry through the same browse -> review -> install path as setup.
    std::uint64_t planned{};
    if (mode == "resume" || mode == "recover" || mode == "retry") {
        chart_api::chart::PackRequest browse;
        browse.action = chart_api::chart::PackAction::available;
        auto catalog = chart_api::packs::manage(session, browse, false, {}, {});
        expect(bool(catalog.catalogue), "Missing catalogue snapshot");
        request.catalogue = catalog.catalogue;
        request.preview = true;
        auto review = chart_api::packs::manage(session, request, false, {}, {});
        expect(review.catalogue == catalog.catalogue, "Preview changed the catalogue");
        planned = review.downloadBytes;
        request.preview = false;
    }

    std::mutex mutex;
    json events = json::array();
    std::map<std::string, unsigned> active;
    unsigned peak{};
    bool invalidProgress{}, waited{};
    request.onProgress = [&](const chart_api::chart::PackInstallProgress& e) {
        std::lock_guard lock(mutex);
        active[e.packId] = e.activeTransfers;
        unsigned count{};
        for (const auto& [_, n] : active) count += n;
        peak = std::max(peak, count);
        invalidProgress |= count > session.transferLimit || e.bytesDownloaded > e.bytesToDownload ||
                           e.bytesExtracted > e.bytesToExtract ||
                           (e.activeTransfers && e.stage != Stage::downloading) ||
                           (e.stage == Stage::waitingForInstall && e.bytesDownloaded != e.bytesToDownload);
        waited |= e.stage == Stage::waitingForInstall;
        if (e.stage == Stage::extracting || e.stage == Stage::registering || e.stage == Stage::installed)
            events.push_back({now(), e.packId, e.stage == Stage::extracting ? "extract" :
                                               e.stage == Stage::registering ? "register" : "done"});
    };
    std::jthread watcher;
    if (mode == "cancel") {
        watcher = std::jthread([&](std::stop_token quit) {
            while (!quit.stop_requested() && !fs::exists(work / "cancel")) std::this_thread::sleep_for(2ms);
            if (!quit.stop_requested()) stop.request_stop();
        });
    }
    const auto begin = now();
    bool failed = false, cancelled = false;
    try {
        chart_api::packs::manage(session, request, false, stop.get_token(), {}, &std::cerr);
    } catch (const chart::DownloadCanceled&) {
        failed = cancelled = true;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        failed = true;
    }
    const auto end = now();
    expect(!hold && !flushed, "Cancellation waited for the disk");
    letGo = true;
    const bool stopped = mode == "cancel" || mode == "flush";
    expect(!invalidProgress && std::ranges::all_of(active, [](const auto& p) { return !p.second; }),
           "Invalid progress or transfer still active");
    expect(!stall && !failWrite && cancelled == stopped, "Unexpected cancellation or missing disk sync");
    // Others finish behind a slow map or a slow disk.
    expect(waited || (mode != "stall" && mode != "basemap"), "No pack waited for the installer");
    const bool partial = mode == "fail" || mode == "disk";
    expect(failed == (stopped || partial), "Unexpected install status");
    chart_api::chart::PackRequest verify;
    verify.action = chart_api::chart::PackAction::verify;
    verify.allInstalled = true;
    const auto verified = chart_api::packs::manage(session, verify, true, {}, {}).verified;
    expect(verified.size() == (stopped ? 0u : partial ? 7u : 8u), "Wrong registry contents");
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    std::cout << json{{"events", events}, {"elapsed", end - begin}, {"end", end},
                      {"planned", planned}, {"reported", peak}, {"rss_kib", usage.ru_maxrss}}
              << '\n';
} catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
}
