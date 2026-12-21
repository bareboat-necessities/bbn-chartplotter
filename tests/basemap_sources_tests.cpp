/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/basemap_sources.hpp"
#include "charts/basemap_mesh.hpp"
#include "charts/basemap_runtime.hpp"
#include "core/navigation.hpp"
#include "downloader/downloads.hpp"
#include "downloader/http_fetch.hpp"
#include "scheduler/resource_manager.hpp"
#include "scheduler/worker_pool.hpp"
#include "cache/cache_lock.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <gdal_priv.h>
#include <lzma.h>
#include <ogrsf_frmts.h>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using chart::BasemapResolution;

constexpr std::string_view root = "RncProductCatalogChartCatalogs";
constexpr std::string_view endpoint = "https://github.com/chartcatalogs/shapefiles/releases/download/";
constexpr std::string_view timestamp = "2024-04-20T00:00:00Z";
constexpr std::string_view version = "fixture.1";
constexpr std::string_view crudeStem = "basemap_crude_10x10";
constexpr std::size_t readAheadCapacity = 8;

struct ReadAheadCancellation {
    ReadAheadCancellation() { active = this; }
    ~ReadAheadCancellation() { active = nullptr; }

    static inline ReadAheadCancellation* active{};
    std::stop_source stop;
    std::mutex mutex;
    std::condition_variable changed;
    std::size_t expandedBlocks{};
};

void require(bool condition, std::string_view message) {
    if (!condition) throw std::runtime_error(std::string(message));
}

struct Scratch {
    fs::path directory;
    Scratch() {
        auto name = (fs::temp_directory_path() / "bbn-basemap-source-XXXXXX").string();
        require(mkdtemp(name.data()) != nullptr, "Cannot create fixture directory");
        directory = name;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(directory, ignored);
    }
};

void write(const fs::path& path, std::string_view contents) {
    fs::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    output << contents;
    output.close();
    require(static_cast<bool>(output), "Cannot write fixture file");
}

std::string catalogueEntry(std::string_view id, std::string_view url, std::string_view date) {
    return "<chart><number>" + std::string(id) + "</number><zipfile_location>" + std::string(url) +
        "</zipfile_location><zipfile_datetime_iso8601>" + std::string(date) +
        "</zipfile_datetime_iso8601></chart>";
}

std::string catalogue(std::string_view charts) {
    return "<" + std::string(root) + ">" + std::string(charts) + "</" + std::string(root) + ">";
}

std::string packageUrl(std::string_view tag, std::string_view level) {
    return std::string(endpoint) + std::string(tag) + "/basemap_" + std::string(level) + ".tar.xz";
}

template<class Operation>
bool rejects(const Operation& run) {
    try {
        run();
    } catch (const std::runtime_error&) {
        return true;
    }
    return false;
}

void checkDownloadCheckpointLimit(const Scratch& scratch) {
    constexpr std::uint64_t limit = 7;
    const auto destination = scratch.directory / "checkpoint" / "fixture.tar.xz";
    const auto part = fs::path(destination.string() + ".part");
    const auto validator = chart::httpValidatorFile(part);
    auto budgets = chart::ResourceBudgets{};
    // A denied reservation ends each attempt before opening a connection.
    budgets.temporaryBytes = 1;
    const chart::ResourceManager limited(budgets);
    const auto download = [&](std::stop_token stop = {}) {
        (void)chart::downloadChartPackage("https://example.invalid/archive", destination, limit,
            [](const fs::path&) {}, stop, {}, 1, &limited);
    };

    write(part, "1234567");
    chart::writeHttpValidator(validator, {"\"fixture\"", {}});
    std::stop_source canceled;
    canceled.request_stop();
    require(rejects([&] { download(canceled.get_token()); }) && fs::exists(part) && fs::exists(validator),
        "Canceling before a retry must preserve the exact-limit checkpoint");
    require(rejects([&] { download(); }) && !fs::exists(part) && !fs::exists(validator),
        "An exact-limit checkpoint must be cleared before starting a fresh transfer");

    write(part, "123456");
    chart::writeHttpValidator(validator, {"\"fixture\"", {}});
    require(rejects([&] { download(); }) && fs::file_size(part) == limit - 1 && fs::exists(validator),
        "A smaller checkpoint must remain resumable when transfer admission fails");
    require(!fs::exists(destination), "A checkpoint must never be published without a validated transfer");
}

void parseCatalogue(const Scratch& scratch) {
    const auto input = scratch.directory / "catalogue.xml";
    const auto crude = catalogueEntry("basemap_c", packageUrl(version, "crude"), timestamp);
    const auto older = catalogueEntry("basemap_c", packageUrl("fixture.0", "crude"), "2024-01-01T00:00:00Z");
    const auto medium = catalogueEntry("basemap_i", packageUrl(version, "medium"), timestamp);
    write(input, catalogue(medium + crude + older));
    const auto entries = chart::readBasemapCatalogue(input);
    require(entries.size() == 2 && entries[0].resolution == BasemapResolution::crude &&
        entries[0].version == version && entries[1].resolution == BasemapResolution::medium,
        "Catalogue must select the newest release and interpret the medium catalogue ID");
    const auto badCatalogue = [&](std::string_view contents) {
        write(input, contents);
        return rejects([&] { (void)chart::readBasemapCatalogue(input); });
    };
    require(badCatalogue(catalogue(crude + catalogueEntry("basemap_c", packageUrl("different", "crude"), timestamp))),
        "Reject conflicting releases for the same timestamp");
    const auto alternateOlder = catalogueEntry("basemap_c", packageUrl("older", "crude"), "2024-01-01T00:00:00Z");
    for (const auto& charts : {older + alternateOlder + crude, crude + alternateOlder + older}) {
        write(input, catalogue(charts));
        const auto selected = chart::readBasemapCatalogue(input);
        require(selected.size() == 1 && selected[0].version == version,
            "Ignore superseded release conflicts consistently in either catalogue order");
    }
    require(badCatalogue(catalogue(catalogueEntry("basemap_c", packageUrl("../old", "crude"), timestamp))),
        "Reject release paths with unchecked components");
    require(badCatalogue(catalogue(catalogueEntry("basemap_c", packageUrl(version, "crude"), "2024-02-30T00:00:00Z"))),
        "Reject impossible dates");
    require(badCatalogue("<" + std::string(root) + ">" + crude), "Reject truncated XML");
    require(badCatalogue("<!DOCTYPE test [<!ENTITY local SYSTEM 'file:///etc/passwd'>]>" + catalogue(crude)),
        "Reject catalogue entities");
}

enum class ShapeRecords { polygons, nullOnly, nullThenPolygon };

fs::path shapefile(const fs::path& directory, std::string_view stem, double offset = 0.0,
                   ShapeRecords records = ShapeRecords::polygons, std::size_t polygonCount = 1) {
    fs::create_directories(directory);
    const auto path = directory / (std::string(stem) + ".shp");
    auto* driver = GetGDALDriverManager()->GetDriverByName("ESRI Shapefile");
    require(driver != nullptr, "GDAL shapefile driver must be installed");
    const std::unique_ptr<GDALDataset, decltype(&GDALClose)> dataset(
        driver->Create(path.c_str(), 0, 0, 0, GDT_Unknown, nullptr), GDALClose);
    require(dataset != nullptr, "Cannot create fixture shapefile");
    OGRSpatialReference reference;
    require(reference.SetWellKnownGeogCS("WGS84") == OGRERR_NONE, "Cannot create fixture CRS");
    auto* layer = dataset->CreateLayer(std::string(stem).c_str(), &reference, wkbPolygon, nullptr);
    require(layer != nullptr, "Cannot create fixture polygon layer");
    if (records != ShapeRecords::polygons) {
        const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> empty(
            OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
        require(layer->CreateFeature(empty.get()) == OGRERR_NONE, "Cannot write fixture null shape record");
        if (records == ShapeRecords::nullOnly) return path;
    }
    auto ring = std::make_unique<OGRLinearRing>();
    ring->addPoint(offset, 0);
    ring->addPoint(offset, 1);
    ring->addPoint(offset + 1, 1);
    ring->addPoint(offset + 1, 0);
    ring->closeRings();
    auto polygon = std::make_unique<OGRPolygon>();
    polygon->addRingDirectly(ring.release());
    const std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)> feature(
        OGRFeature::CreateFeature(layer->GetLayerDefn()), OGRFeature::DestroyFeature);
    feature->SetGeometryDirectly(polygon.release());
    for (std::size_t i = 0; i < polygonCount; ++i) {
        feature->SetFID(OGRNullFID);
        require(layer->CreateFeature(feature.get()) == OGRERR_NONE, "Cannot write fixture geometry");
    }
    return path;
}

std::string sha256(std::string_view contents) {
    std::array<unsigned char, 32> binary{};
    unsigned size{};
    require(EVP_Digest(contents.data(), contents.size(), binary.data(), &size, EVP_sha256(), nullptr) == 1 &&
        size == binary.size(), "Cannot hash archive fixture");
    const std::string_view digits = "0123456789abcdef";
    std::string result;
    for (const auto value : binary) {
        result += digits[value >> 4];
        result += digits[value & 15];
    }
    return result;
}

fs::path packagePath(const fs::path& cache, std::string_view level) {
    return cache / "basemap" / "downloads" / level /
        (sha256(packageUrl(version, level) + std::string(timestamp)) + ".tar.xz");
}

void createArchive(const fs::path& package, const fs::path& source, bool unsafe = false, bool compress = true) {
    fs::create_directories(package.parent_path());
    const std::unique_ptr<archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
    require(writer && archive_write_set_format_ustar(writer.get()) == ARCHIVE_OK &&
        (!compress || archive_write_add_filter_xz(writer.get()) == ARCHIVE_OK) &&
        archive_write_open_filename(writer.get(), package.c_str()) == ARCHIVE_OK, "Cannot create XZ/TAR fixture");
    for (const auto& file : fs::directory_iterator(source)) {
        if (!file.is_regular_file()) continue;
        const std::unique_ptr<archive_entry, decltype(&archive_entry_free)> member(archive_entry_new(), archive_entry_free);
        auto name = file.path().filename().string();
        if (unsafe) name.insert(0, "../");
        archive_entry_set_pathname(member.get(), name.c_str());
        archive_entry_set_size(member.get(), static_cast<la_int64_t>(file.file_size()));
        archive_entry_set_filetype(member.get(), AE_IFREG);
        archive_entry_set_perm(member.get(), 0644);
        require(archive_write_header(writer.get(), member.get()) == ARCHIVE_OK, "Cannot write archive fixture header");
        std::ifstream input(file.path(), std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(input)), {});
        require(archive_write_data(writer.get(), bytes.data(), bytes.size()) ==
            static_cast<la_ssize_t>(bytes.size()), "Cannot write archive fixture data");
    }
    require(archive_write_close(writer.get()) == ARCHIVE_OK, "Cannot finish archive fixture");
}

void backgroundInstall(const Scratch& scratch) {
    using namespace std::chrono_literals;
    using chart::Priority;
    const auto cache = scratch.directory / "online";
    constexpr std::array ids{"basemap_c", "basemap_l", "basemap_i", "basemap_h", "basemap_f"};
    std::string entries;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto name = chart::basemapResolutionName(static_cast<BasemapResolution>(i));
        const auto files = scratch.directory / name;
        shapefile(files, "basemap_" + std::string(name));
        createArchive(packagePath(cache, name), files);
        entries += catalogueEntry(ids[i], packageUrl(version, name), timestamp);
    }
    write(cache / "basemap/catalogue.xml", catalogue(entries));
    const auto resources = std::make_shared<chart::ResourceManager>();
    chart::WorkerPool workers(1, resources);
    const chart::View view{chart::mercator(0.1, 0.1), 1.0};
    const auto waitFor = [](auto ready, std::string_view message) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!ready()) {
            require(std::chrono::steady_clock::now() < deadline, message);
            std::this_thread::sleep_for(1ms);
        }
    };
    // Keep the only geometry worker busy. A request must wait behind
    // visible charts and cancelling it must not join that unrelated job.
    std::promise<void> release, started;
    auto occupied = workers.submit(Priority::visibleChart, [&] {
        started.set_value();
        release.get_future().wait_for(8s);
    });
    started.get_future().wait();
    const auto queued = [&] {
        return workers.snapshot().queued[static_cast<std::size_t>(Priority::nearbyChart)];
    };
    {
        chart::BasemapRuntime first(workers, cache, resources);
        first.updateInstallation(true);
        waitFor(queued, "Background geometry did not queue at the lowest priority");
    }
    require(!queued() && occupied.wait_for(0s) != std::future_status::ready,
            "Shutting down did not cancel queued basemap work independently");
    release.set_value();
    occupied.get();
    require(chart::installedBasemapSources(cache).size() == 1 && !fs::exists(packagePath(cache, "low")) &&
            fs::exists(packagePath(cache, "crude")),
            "A cancelled preparation should leave just its installed source ready to resume");

    // Hold Medium until the stationary viewer has presented Low. The normal
    // external inventory poll takes four seconds, longer than each wait.
    const auto lockPath = chart::basemapPreparationLockPath(cache, BasemapResolution::medium);
    fs::create_directories(lockPath.parent_path());
    std::optional<chart::CacheLock> holdMedium(std::in_place, lockPath, std::stop_token{});
    chart::BasemapRuntime map(workers, cache, resources);
    const auto shows = [&](std::string_view resolution) {
        map.update(view, {400, 300});
        return map.settled() && map.profileReport().find(resolution) != std::string::npos;
    };
    map.updateInstallation(false);
    waitFor([&] { return shows("resolution natural-earth"); }, "Missing initial bundled coastline");
    map.updateInstallation(true);
    waitFor([&] { return shows("resolution low"); }, "Low was not published ahead of Medium");
    require(map.usingOsm(), "The stationary viewer failed to switch to OSM");
    map.confirmPresentation();
    const auto previous = map.renderSet().pages.front().geometry;
    holdMedium.reset();
    waitFor([&] { return shows("resolution full"); }, "The stationary viewer failed to upgrade through Full");
    require(std::ranges::any_of(map.renderSet().pages, [&](const auto& page) {
        return page.geometry == previous && !page.target;
    }) && map.confirmPresentation(), "Upgrade discarded visible coverage before presentation");
    const chart::BasemapMeshStore store(cache);
    require(!store.available(BasemapResolution::crude), "Background preparation should skip Crude");
    for (std::size_t i = 1; i < ids.size(); ++i) {
        require(store.available(static_cast<BasemapResolution>(i)), "An intermediate mesh was skipped");
    }
}

void localImport(const Scratch& scratch) {
    const auto cache = scratch.directory / "import-cache";
    const auto input = scratch.directory / "import-source";
    (void)shapefile(input, crudeStem);
    const auto installed = chart::importBasemapSources(cache, input);
    require(installed.size() == 1 && installed[0].resolution == BasemapResolution::crude &&
        installed[0].sourceBytes > 0 && installed[0].archiveBytes == 0 && installed[0].fingerprint.size() == 64,
        "Import must publish a hashed local source");
    const auto again = chart::importBasemapSources(cache, input);
    require(again[0].shapefile == installed[0].shapefile && again[0].fingerprint == installed[0].fingerprint,
        "Repeated imports must reuse the immutable source");
    const auto manifest = cache / "basemap" / "manifest.json";
    require(fs::is_regular_file(manifest), "A successful local import must write the active manifest");

    // A copied or unpacked cache has the same files with other modification
    // times. Keep its sources and record the new times once.
    const auto copied = scratch.directory / "import-cache-copy";
    fs::copy(cache, copied, fs::copy_options::recursive);
    for (const auto& entry : fs::recursive_directory_iterator(copied / "basemap" / "sources")) {
        if (entry.is_regular_file()) {
            fs::last_write_time(entry.path(), fs::last_write_time(entry.path()) - std::chrono::hours(25));
        }
    }
    const auto manifestText = [](const fs::path& file) {
        std::ifstream input(file, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(input), {});
    };
    const auto copiedManifest = copied / "basemap" / "manifest.json";
    const auto original = manifestText(copiedManifest);
    const auto reused = chart::installedBasemapSources(copied);
    const auto recorded = manifestText(copiedManifest);
    require(reused.size() == 1 && reused[0].fingerprint == installed[0].fingerprint &&
        reused[0].shapefile.string().starts_with((copied / "basemap" / "sources").string()),
        "A copied cache must keep its basemap sources");
    require(recorded != original && recorded.find("\"modifiedNs\"") != std::string::npos &&
        chart::installedBasemapSources(copied).size() == 1 && manifestText(copiedManifest) == recorded,
        "A copied cache must record its new modification times once");

    // Leave the manifest alone while an entry cannot be confirmed, such as a
    // source that cannot be read for now, so its registration survives.
    const auto levels = scratch.directory / "two-levels";
    (void)shapefile(levels, crudeStem);
    (void)shapefile(levels, "basemap_low", 10.0);
    const auto both = scratch.directory / "two-level-cache";
    const auto pair = chart::importBasemapSources(both, levels);
    require(pair.size() == 2, "Cannot import two basemap levels");
    const auto partial = scratch.directory / "two-level-copy";
    fs::copy(both, partial, fs::copy_options::recursive);
    for (const auto& entry : fs::recursive_directory_iterator(partial / "basemap" / "sources")) {
        if (entry.is_regular_file()) {
            fs::last_write_time(entry.path(), fs::last_write_time(entry.path()) - std::chrono::hours(25));
        }
    }
    const auto unreadable = partial / pair[1].shapefile.parent_path().lexically_relative(both);
    fs::rename(unreadable, unreadable.string() + ".away");
    const auto partialManifest = partial / "basemap" / "manifest.json";
    const auto registered = manifestText(partialManifest);
    require(chart::installedBasemapSources(partial).size() == 1 && manifestText(partialManifest) == registered,
        "An unconfirmed basemap source lost its registration");
    fs::rename(unreadable.string() + ".away", unreadable);
    require(chart::installedBasemapSources(partial).size() == 2 && manifestText(partialManifest) != registered,
        "A readable basemap source must be listed again, with its new times recorded");

    const auto invalid = scratch.directory / "bad-import";
    (void)shapefile(invalid, crudeStem, 30.0);
    const auto low = shapefile(invalid, "basemap_low");
    auto missing = low;
    missing.replace_extension(".prj");
    fs::remove(missing);
    require(rejects([&] { (void)chart::importBasemapSources(cache, invalid); }),
        "A later invalid level must interrupt the import");
    const auto stillInstalled = chart::installedBasemapSources(cache);
    require(stillInstalled.size() == 1 && stillInstalled[0].shapefile == installed[0].shapefile,
        "A bad replacement must preserve the active source");
    fs::resize_file(installed[0].shapefile, 16);
    require(chart::installedBasemapSources(cache).empty(), "A truncated source must be rejected on discovery");
    const auto repaired = chart::importBasemapSources(cache, input);
    require(repaired.size() == 1 && repaired[0].fingerprint == installed[0].fingerprint &&
        fs::file_size(repaired[0].shapefile) > 16, "Reimporting original geometry must repair damaged source files");

    const auto replacement = scratch.directory / "null-replacement";
    const auto replacementFile = shapefile(replacement, crudeStem, 45.0, ShapeRecords::nullOnly);
    require(rejects([&] { (void)chart::importBasemapSources(cache, replacement); }),
        "Reject polygon shapefiles that contain only null geometry");
    require(chart::installedBasemapSources(cache)[0].fingerprint == repaired[0].fingerprint,
        "Rejecting a null shapefile must preserve the active import");
    for (const auto& part : fs::directory_iterator(replacementFile.parent_path())) fs::remove(part.path());
    (void)shapefile(replacement, crudeStem, 45.0, ShapeRecords::nullThenPolygon);
    std::string replacementFingerprint;
    {
        const chart::CacheLock reader(chart::basemapPreparationLockPath(cache, BasemapResolution::crude), {});
        const auto replaced = chart::importBasemapSources(cache, replacement);
        require(replaced.size() == 1 && replaced[0].fingerprint != repaired[0].fingerprint,
            "An initial null record must not prevent importing real polygons");
        replacementFingerprint = replaced[0].fingerprint;
        require(fs::exists(repaired[0].shapefile), "Retain raw source geometry while preparation holds its level lock");
    }
    const auto wrapped = chart::importBasemapSources(cache, replacement, {}, nullptr, true);
    require(wrapped.size() == 1 && wrapped[0].wrapAntimeridian && wrapped[0].fingerprint != replacementFingerprint &&
        chart::installedBasemapSources(cache)[0].wrapAntimeridian,
        "Antimeridian interpretation must persist and distinguish otherwise identical local editions");
    require(!fs::exists(repaired[0].shapefile) &&
        chart::basemapSourceStorage(cache).sourceBytes == wrapped[0].sourceBytes,
        "Explicit maintenance reclaims superseded raw source geometry after the lease ends");
}

void checkConcatenatedStreams(const Scratch& scratch) {
    const auto source = scratch.directory / "stream-source";
    (void)shapefile(source, crudeStem, 0.0, ShapeRecords::polygons, 18000);
    const auto tar = scratch.directory / "uncompressed.tar";
    createArchive(tar, source, false, false);
    std::ifstream input(tar, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(input)), {});
    std::string archive;
    const auto append = [&](std::string_view chunk) {
        std::vector<std::uint8_t> encoded(lzma_stream_buffer_bound(chunk.size()));
        std::size_t count{};
        require(lzma_easy_buffer_encode(0, LZMA_CHECK_CRC64, nullptr,
            reinterpret_cast<const std::uint8_t*>(chunk.data()), chunk.size(),
            encoded.data(), &count, encoded.size()) == LZMA_OK, "Cannot encode a basemap stream");
        archive.append(reinterpret_cast<const char*>(encoded.data()), count);
        archive.append(4, '\0');
    };
    // Split in the middle of headers and members. An empty intermediate
    // stream must not signal end of TAR. Exercise more streams than slots.
    append(std::string_view(bytes).substr(0, 73));
    append("");
    constexpr std::size_t chunkBytes = 333333;
    for (std::size_t offset = 73; offset < bytes.size(); offset += chunkBytes) {
        append(std::string_view(bytes).substr(offset, chunkBytes));
    }
    const auto tail = archive.size();
    append(std::string(4096, '\0'));
    const auto entry = catalogueEntry("basemap_c", packageUrl(version, "crude"), timestamp);
    const auto run = [&](std::string_view name, unsigned jobs, unsigned mib, unsigned expected) {
        const auto cache = scratch.directory / name;
        write(cache / "basemap" / "catalogue.xml", catalogue(entry));
        write(packagePath(cache, "crude"), archive);
        chart::ResourceBudgets budget;
        budget.temporaryBytes = mib << 20;
        const chart::ResourceManager resources(budget);
        std::optional<chart::BasemapArchiveProfile> profile;
        const auto result = chart::installBasemapSources(cache, BasemapResolution::crude, true, false, {}, &resources,
            [&](const auto& update) {
                if (update.archiveProfile) {
                    require(update.bytes == archive.size(), "Incorrect total for concatenated XZ input");
                    profile = update.archiveProfile;
                }
            }, {.profile = true, .decodeJobs = jobs});
        require(profile && profile->decoders == expected && result.size() == 1 &&
            resources.snapshot().peakTemporaryBytes <= budget.temporaryBytes && resources.snapshot().temporaryBytes == 0,
            "XZ concurrency or reservation does not match the worker and memory limits");
        return result.front().fingerprint;
    };
    const auto serial = run("streams-serial", 1, 80, 1);
    require(run("streams-small", 4, 80, 1) == serial && run("streams-two", 2, 256, 2) == serial &&
            run("streams-four", 8, 384, 4) == serial, "Parallel XZ changed an installed source component");
    // Leave the index and footer valid but corrupt the last XZ block after
    // the TAR terminator. All stream checks must finish before publication.
    archive[tail + 25] ^= 1;
    require(rejects([&] { (void)run("streams-corrupt", 4, 384, 4); }) &&
        chart::installedBasemapSources(scratch.directory / "streams-corrupt").empty(),
        "A damaged trailing XZ stream was published");
}

void recoverDownload(const Scratch& scratch) {
    const auto cache = scratch.directory / "recover-cache";
    const auto source = scratch.directory / "archive-source";
    const auto low = scratch.directory / "archive-low";
    (void)shapefile(source, crudeStem);
    (void)shapefile(low, "basemap_low");
    const auto crude = catalogueEntry("basemap_c", packageUrl(version, "crude"), timestamp);
    const auto lowEntry = catalogueEntry("basemap_l", packageUrl(version, "low"), timestamp);
    write(cache / "basemap" / "catalogue.xml", catalogue(crude + lowEntry));
    const auto interrupted = cache / "basemap" / "sources" / ".staging" / "interrupted.txt";
    write(interrupted, "unpublished");
    const auto package = packagePath(cache, "crude");
    createArchive(package, source);
    const auto archiveBytes = fs::file_size(package);
    const auto incomplete = packagePath(cache, "low");
    createArchive(incomplete, low, true);
    std::vector<chart::BasemapSourceProgress> progress;
    const auto report = [&](const auto& update) { progress.push_back(update); };
    require(rejects([&] {
        (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, {}, nullptr, report);
    }),
        "Reject a cached TAR with a traversal path while offline");
    require(!progress.empty() && std::ranges::none_of(progress, [](const auto& update) {
        return update.archiveProfile.has_value();
    }),
        "Ordinary installation does not emit archive timings");
    require(!fs::exists(interrupted) && !fs::exists(incomplete),
        "Discard interrupted extraction and a defective completed archive");
    const auto installed = chart::installedBasemapSources(cache);
    require(installed.size() == 1 && installed[0].version == version &&
        installed[0].archiveBytes == archiveBytes && !fs::exists(package),
        "Recover a completed archive offline and keep it installed if a later level fails");
    createArchive(incomplete, low);
    fs::resize_file(incomplete, fs::file_size(incomplete) - 10);
    require(rejects([&] {
        (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, {}, nullptr, {},
                                           {.decodeJobs = 2});
    }),
        "Reject a truncated XZ even if the TAR members have already been decoded");
    require(chart::installedBasemapSources(cache).size() == 1,
        "Discarding a corrupt generation must preserve existing resolutions");
    createArchive(incomplete, low);
    write(cache / "basemap" / "catalogue.xml", catalogue(lowEntry));
    auto budgets = chart::ResourceBudgets{};
    budgets.temporaryBytes = 70U << 20;
    const chart::ResourceManager limited(budgets);
    require(rejects([&] { (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, {}, &limited); }) &&
        fs::is_regular_file(incomplete), "Keep a completed archive when local extraction cannot reserve its memory");
    budgets.temporaryBytes = 71U << 20;
    const chart::ResourceManager adequate(budgets);
    budgets.temporaryBytes = 80U << 20;
    const chart::ResourceManager readAhead(budgets);
    using Phase = chart::BasemapSourcePhase;
    std::stop_source canceled;
    require(rejects([&] {
        (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, canceled.get_token(), &readAhead,
            [&](const auto& update) { if (update.phase == Phase::extracting) canceled.request_stop(); }, {.decodeJobs = 2});
    }) && fs::is_regular_file(incomplete) && chart::installedBasemapSources(cache).size() == 1,
        "Canceling extraction keeps its complete archive and the previously installed resolution");

    const auto largeLow = scratch.directory / "large-archive-low";
    const auto largeShape = shapefile(largeLow, "basemap_low", 0.0, ShapeRecords::polygons, 16'000);
    require(fs::file_size(largeShape) > (2U << 20), "Cancellation fixture must exceed the decoded read-ahead window");
    createArchive(incomplete, largeLow);
    const auto completeSize = fs::file_size(incomplete);
    {
        ReadAheadCancellation fullWindow;
        require(rejects([&] {
            (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, fullWindow.stop.get_token(),
                                               &readAhead, {}, {.decodeJobs = 2});
        }) && fullWindow.stop.stop_requested() && fullWindow.expandedBlocks == readAheadCapacity,
            "Cancel extraction after the worker has filled the read-ahead window");
    }
    require(fs::is_regular_file(incomplete) && fs::file_size(incomplete) == completeSize &&
        chart::installedBasemapSources(cache).size() == 1 && readAhead.snapshot().temporaryBytes == 0,
        "Full-window cancellation releases the worker and keeps the archive and installed source");

    progress.clear();
    const auto completed = chart::installBasemapSources(cache, BasemapResolution::low, true, false, {}, &adequate,
                                                       report, {.profile = true, .decodeJobs = 2});
    require(completed.size() == 2 && completed[1].resolution == BasemapResolution::low && !fs::exists(incomplete),
        "Complete the recovery when the catalogue only lists the level still missing");
    require(!progress.empty() && progress.front().phase == Phase::catalogue &&
        progress.back().phase == Phase::installed && progress.back().resolution == BasemapResolution::low &&
        std::ranges::count_if(progress, [](const auto& update) { return update.archiveProfile.has_value(); }) == 1 &&
        std::ranges::any_of(progress, [&](const auto& update) {
            return update.phase == Phase::extracting && update.bytes == completed[1].archiveBytes &&
                update.totalBytes == update.bytes && update.archiveProfile &&
                update.archiveProfile->outputBytes == completed[1].sourceBytes &&
                update.archiveProfile->decodeTime > decltype(update.elapsed)::zero() && !update.archiveProfile->readAhead;
        }) && std::ranges::none_of(progress, [](const auto& update) { return update.phase == Phase::downloading; }),
        "Offline archive recovery reports extraction and installation without transfer activity");
    progress.clear();
    (void)chart::installBasemapSources(cache, BasemapResolution::low, true, false, {}, &adequate, report);
    require(progress.empty(), "Warm installation does not reopen the catalogue or source archives");
    require(chart::basemapSourceStorage(cache).temporaryBytes == 0, "Completed installation must release staging space");

    const auto readAheadCache = scratch.directory / "read-ahead-cache";
    write(readAheadCache / "basemap" / "catalogue.xml", catalogue(crude));
    createArchive(packagePath(readAheadCache, "crude"), source);
    const auto threaded = chart::installBasemapSources(readAheadCache, BasemapResolution::crude, true, false, {},
                                                      &readAhead, report, {.profile = true, .decodeJobs = 2});
    require(threaded.size() == 1 && threaded[0].fingerprint == installed[0].fingerprint &&
        std::ranges::any_of(progress, [](const auto& update) {
            return update.archiveProfile && update.archiveProfile->readAhead;
        }), "Read-ahead must install the same source and report its use");
}

} // namespace

extern "C" lzma_ret __real_lzma_code(lzma_stream* stream, lzma_action action);
extern "C" lzma_ret __wrap_lzma_code(lzma_stream* stream, lzma_action action) {
    const auto available = stream->avail_out;
    const auto status = __real_lzma_code(stream, action);
    // ArchiveInput returns a block once lzma_code produces any bytes.
    if (auto* test = ReadAheadCancellation::active; test && stream->avail_out < available) {
        const std::lock_guard lock(test->mutex);
        ++test->expandedBlocks;
        test->changed.notify_all();
    }
    return status;
}

extern "C" int __real_archive_read_open(archive*, void*, archive_open_callback*, archive_read_callback*,
                                         archive_close_callback*);
extern "C" int __wrap_archive_read_open(archive* reader, void* data, archive_open_callback* open,
                                        archive_read_callback* read, archive_close_callback* close) {
    // The worker has started, but libarchive cannot consume any block while
    // this test waits for the decoder to fill the window.
    if (auto* test = ReadAheadCancellation::active) {
        std::unique_lock lock(test->mutex);
        if (!test->changed.wait_for(lock, std::chrono::seconds(10), [&] {
            return test->expandedBlocks == readAheadCapacity;
        })) {
            archive_set_error(reader, 0, "Fixture decoder did not fill the read-ahead window");
            return ARCHIVE_FATAL;
        }
        lock.unlock();
        test->stop.request_stop();
    }
    return __real_archive_read_open(reader, data, open, read, close);
}

int main() {
    try {
        GDALAllRegister();
        const Scratch scratch;
        parseCatalogue(scratch);
        checkDownloadCheckpointLimit(scratch);
        backgroundInstall(scratch);
        localImport(scratch);
        recoverDownload(scratch);
        checkConcatenatedStreams(scratch);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
