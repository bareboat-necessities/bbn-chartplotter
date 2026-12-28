/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "charts/cache_pruning.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/inventory_store.hpp"
#include "portrayal/portrayal.hpp"
#include "raster/raster_tile_cache.hpp"
#include "relief/world_relief.hpp"
#include "cache/cache_file.hpp"

#ifdef CHART_API_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif

#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::system_clock;

constexpr std::size_t activeDays = 30;
constexpr auto leftoverAge = std::chrono::hours(24);
constexpr auto activityName = ".cache-activity";

constexpr std::array leftoverPrefixes{std::string_view(stagedFilePrefix), std::string_view(".staging-"),
                                      std::string_view(".enc-"), std::string_view(".catalogue-"),
                                      std::string_view(".catalog-"), std::string_view(".noaa-raster-")};

std::int64_t dayNumber(Clock::time_point time) {
    return std::chrono::floor<std::chrono::days>(time.time_since_epoch()).count();
}

std::optional<Clock::time_point> modified(const fs::path& path) {
    chart::platform::FileInfo info {};
    if (chart::platform::lstat(path, &info) != 0) return std::nullopt;
    return Clock::time_point(std::chrono::duration_cast<Clock::duration>(
        std::chrono::seconds(info.st_mtim.tv_sec) + std::chrono::nanoseconds(info.st_mtim.tv_nsec)));
}

bool leftoverName(std::string_view name) {
    return name.find(".partial-") != std::string_view::npos ||
           std::ranges::any_of(leftoverPrefixes, [&](std::string_view prefix) { return name.starts_with(prefix); });
}

// noaa-CELL-DIGEST.mesh
std::optional<std::string> noaaCell(std::string_view name) {
    constexpr std::string_view prefix = "noaa-", suffix = ".mesh";
    constexpr std::size_t digest = 64;
    if (!name.starts_with(prefix) || !name.ends_with(suffix) ||
        name.size() < prefix.size() + digest + 2 + suffix.size()) {
        return std::nullopt;
    }
    const auto separator = name.size() - suffix.size() - digest - 1;
    if (name[separator] != '-' || separator <= prefix.size()) return std::nullopt;
    return std::string(name.substr(prefix.size(), separator - prefix.size()));
}

class Pruner {
public:
    Pruner(Clock::time_point now, std::optional<Clock::time_point> unusedBefore)
        : now_(now), unusedBefore_(unusedBefore) {}

    void meshes(const fs::path& directory) {
        std::map<std::string, std::vector<std::pair<Clock::time_point, fs::path>>> editions;
        std::vector<fs::path> locks;
        for (const auto& entry : entries(directory)) {
            const auto name = entry.filename().string();
            const auto time = modified(entry);
            if (!time || leftover(name, *time, entry)) continue;
            std::error_code error;
            if (fs::is_directory(fs::symlink_status(entry, error))) {
                if (name.starts_with("archive-")) {
                    if (unused(*time)) remove(entry);
                } else {
                    meshes(entry);
                    if (fs::is_empty(entry, error) && !error) fs::remove(entry, error);
                }
            } else if (name.ends_with(".mesh")) {
                if (unused(*time)) {
                    remove(entry);
                } else if (const auto cell = noaaCell(name)) {
                    editions[*cell].emplace_back(*time, entry);
                }
            } else if (name.ends_with(".lock")) {
                locks.push_back(entry);
            }
        }
        // Keep only each cell's newest edition.
        for (auto& [cell, meshes] : editions) {
            std::ranges::sort(meshes);
            meshes.pop_back();
            for (const auto& mesh : meshes) remove(mesh.second);
        }
        for (const auto& lock : locks) orphanedLock(lock);
    }

    void entriesOf(const fs::path& directory, bool (*managed)(std::string_view) = nullptr) {
        for (const auto& entry : entries(directory)) {
            const auto name = entry.filename().string();
            const auto time = modified(entry);
            if (!time || leftover(name, *time, entry)) continue;
            if ((!managed || managed(name)) && unused(*time)) remove(entry);
        }
    }

    void downloads(const fs::path& directory) {
        for (const auto& entry : entries(directory)) {
            const auto name = entry.filename().string();
            const auto time = modified(entry);
            if (!time || leftover(name, *time, entry)) continue;
            if (name.ends_with(".lock")) orphanedLock(entry);
        }
    }

    void leftovers(const fs::path& directory) {
        for (const auto& entry : entries(directory)) {
            const auto time = modified(entry);
            if (time) leftover(entry.filename().string(), *time, entry);
        }
    }

    void generations(const fs::path& cacheDirectory) {
        const auto directory = cacheDirectory / generationDirectory;
        const auto inventoryPath = cacheDirectory / "chart-inventory.sqlite";
        if (!fs::is_regular_file(inventoryPath)) return;
        InventoryStore inventory(inventoryPath);
        for (const auto& bundle : entries(directory)) {
            const auto fingerprint = bundle.filename().string();
            if (!datasetGenerationFingerprint(fingerprint)) continue;
            const auto descriptor = openDatasetGenerationLease(bundle, true);
            if (descriptor < 0) continue;
            try {
                if (chart::platform::flock(descriptor, LOCK_EX | LOCK_NB) == 0) {
                    // With no staging or read lease, interrupted temporary
                    // files can be removed even inside an active bundle.
                    leftovers(bundle);
                    const auto time = modified(bundle);
                    if (time && now_ - *time > leftoverAge && !inventory.generationProtected(fingerprint) &&
                        collectIndexedGenerations(inventoryPath, bundle, fingerprint)) {
                        remove(bundle);
                        std::error_code removed;
                        if (!fs::exists(bundle, removed) && !removed) {
                            inventory.forgetGenerationObservations(fingerprint);
                        }
                    } else {
#ifdef CHART_API_HAS_FEATURE_DATABASE
                        supersededMeshes(inventoryPath, bundle, fingerprint);
#endif
                    }
                }
            } catch (...) {
                chart::platform::close(descriptor);
                throw;
            }
            chart::platform::close(descriptor);
        }
    }

    [[nodiscard]] const CachePruneResult& result() const { return result_; }

private:
#ifdef CHART_API_HAS_FEATURE_DATABASE
    // The caller holds the exclusive generation lease. Keep every order in
    // every registered index, even when two caches use different ordinals.
    void supersededMeshes(const fs::path& inventory, const fs::path& bundle, const std::string& fingerprint) {
        const auto prefix = preparedOrderPrefix(CHART_CACHE_VERSION);
        const auto prepared = bundle / preparedMeshDirectory;
        std::error_code error;
        if (!fs::is_directory(fs::symlink_status(prepared, error))) return;
        std::vector<fs::path> versions;
        for (const auto& directory : entries(prepared)) {
            const auto name = directory.filename().string();
            if (!name.starts_with(prefix) || name.size() == prefix.size() ||
                name.find_first_not_of(preparedOrderDigits, prefix.size()) != std::string::npos) continue;
            if (fs::is_directory(fs::symlink_status(directory, error))) versions.push_back(directory);
        }
        if (versions.size() < 2) return;
        // A superseded directory can remain solely to hold a publication
        // manifest. Avoid reopening all its indexes on every daily prune.
        const auto hasMeshes = [&](const fs::path& version) {
            for (const auto& config : entries(version)) {
                if (!fs::is_directory(fs::symlink_status(config, error))) continue;
                for (const auto& file : entries(config)) {
                    if (file.extension() == ".mesh") return true;
                }
            }
            return false;
        };
        if (std::ranges::count_if(versions, hasMeshes) < 2) return;
        std::set<fs::path> active;
        try {
            for (const auto& entry : fs::directory_iterator(bundle / generationLedgerDirectory)) {
                if (!datasetGenerationFingerprint(entry.path().filename().string())) continue;
                const FeatureStore store(generationLedgerDatabase(inventory.parent_path(), entry.path()),
                                         FeatureStore::Mode::readOnly, {.pageCacheKiB = 64, .inventory = inventory});
                for (const auto order : store.managedRecordOrders(fingerprint)) {
                    active.emplace(prepared / preparedMeshOrder(CHART_CACHE_VERSION, order));
                }
            }
        } catch (const std::exception&) {
            return; // Retry after a busy or obsolete custom index is available.
        }
        if (active.empty()) return;
        for (const auto& version : versions) {
            if (active.contains(version)) continue;
            for (const auto& config : entries(version)) {
                if (!fs::is_directory(fs::symlink_status(config, error))) continue;
                for (const auto& mesh : entries(config)) {
                    if (mesh.extension() != ".mesh" || !datasetGenerationFingerprint(mesh.stem().string()) ||
                        !fs::is_regular_file(fs::symlink_status(mesh, error))) continue;
                    // Only evict after a replacement of the same configuration
                    // and selector exists. Leave manifests and sources intact.
                    if (std::ranges::any_of(active, [&](const auto& current) {
                        const auto replacement = current / config.filename() / mesh.filename();
                        return fs::is_regular_file(fs::symlink_status(replacement, error)) &&
                               fs::file_size(replacement, error) > 0 && !error;
                    })) {
                        remove(mesh);
                        orphanedLock(mesh.string() + ".lock");
                    }
                }
                if (fs::is_empty(config, error) && !error) fs::remove(config, error);
            }
            if (fs::is_empty(version, error) && !error) fs::remove(version, error);
        }
    }
#endif

    static bool collectIndexedGenerations(const fs::path& inventory, const fs::path& bundle,
                                          const std::string& fingerprint) {
        std::vector<fs::path> databases;
        std::error_code error;
        fs::directory_iterator item(bundle / generationLedgerDirectory, error);
        if (error == std::errc::no_such_file_or_directory) return true;
        if (error) return false;
        for (const fs::directory_iterator end; !error && item != end; item.increment(error)) {
            if (datasetGenerationFingerprint(item->path().filename().string())) databases.push_back(item->path());
        }
        if (error) return false;
        if (databases.empty()) return true;
#ifdef CHART_API_HAS_FEATURE_DATABASE
        const auto descriptor = chart::platform::open((inventory.string() + ".read.lock"),
                                       O_CREAT | O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (descriptor < 0) return false;
        bool collected = false;
        try {
            if (chart::platform::flock(descriptor, LOCK_EX | LOCK_NB) == 0) {
                collected = true;
                for (const auto& entry : databases) {
                    if (!FeatureStore(generationLedgerDatabase(inventory.parent_path(), entry),
                                      FeatureStore::Mode::maintenance, {.inventory = inventory})
                             .collectRetired(fingerprint)) {
                        collected = false;
                    }
                }
            }
        } catch (const std::exception&) {
            // A busy/moved database can be collected on the next pass.
            collected = false;
        }
        chart::platform::close(descriptor);
        return collected;
#else
        static_cast<void>(inventory);
        static_cast<void>(fingerprint);
        return false;
#endif
    }

    static std::vector<fs::path> entries(const fs::path& directory) {
        std::vector<fs::path> result;
        std::error_code error;
        for (fs::directory_iterator item(directory, error), end; !error && item != end; item.increment(error)) {
            result.push_back(item->path());
        }
        return result;
    }

    [[nodiscard]] bool unused(Clock::time_point time) const { return unusedBefore_ && time < *unusedBefore_; }

    bool leftover(std::string_view name, Clock::time_point time, const fs::path& path) {
        if (!leftoverName(name)) return false;
        if (now_ - time > leftoverAge) remove(path);
        return true;
    }

    void remove(const fs::path& path) {
        std::uintmax_t bytes = 0;
        std::error_code error;
        if (fs::is_directory(fs::symlink_status(path, error))) {
            for (fs::recursive_directory_iterator item(path, error), end; !error && item != end;
                 item.increment(error)) {
                std::error_code ignored;
                if (item->is_regular_file(ignored)) bytes += item->file_size(ignored);
            }
        } else {
            bytes = fs::file_size(path, error);
            if (error) bytes = 0;
        }
        error.clear();
        if (fs::remove_all(path, error) > 0 && !error) {
            ++result_.entries;
            result_.bytes += bytes;
        }
    }

    // CacheLock retries when it finds its lock file unlinked.
    void orphanedLock(const fs::path& lock) {
        auto target = lock;
        target.replace_extension();
        std::error_code error;
        if (fs::exists(fs::symlink_status(target, error))) return;
        const int descriptor = chart::platform::open(lock, O_RDONLY | O_CLOEXEC);
        if (descriptor < 0) return;
        if (chart::platform::flock(descriptor, LOCK_EX | LOCK_NB) == 0 && !fs::exists(fs::symlink_status(target, error)) &&
            chart::platform::unlink(lock) == 0) {
            ++result_.entries;
        }
        chart::platform::close(descriptor);
    }

    Clock::time_point now_;
    std::optional<Clock::time_point> unusedBefore_;
    CachePruneResult result_;
};

bool versionedPortrayalFile(std::string_view name) {
    return name.starts_with("s101-") && !current_portrayal_cache_file(name);
}

std::vector<std::int64_t> readActivity(const fs::path& file) {
    std::vector<std::int64_t> days;
    std::ifstream input(file);
    std::int64_t day{};
    while (days.size() < 4 * activeDays && input >> day) days.push_back(day);
    std::ranges::sort(days);
    const auto [first, last] = std::ranges::unique(days);
    days.erase(first, last);
    return days;
}

void writeActivity(const fs::path& file, const std::vector<std::int64_t>& days) {
    std::string text;
    for (const auto day : days) text += std::to_string(day) + '\n';
    publishFile(file, {std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size())});
}

} // namespace

ChartCacheQuota trimPreparedCharts(const fs::path& cacheDirectory, std::uintmax_t limit, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    struct Candidate {
        fs::path path;
        fs::path lock;
        Clock::time_point time;
        std::uintmax_t bytes;
    };
    ChartCacheQuota result;
    std::vector<Candidate> entries;
    std::error_code error;
    for (fs::recursive_directory_iterator it(cacheDirectory / "meshes", error), end;
         !error && it != end && !stop.stop_requested(); it.increment(error)) {
        const auto type = it->symlink_status(error);
        if (fs::is_directory(type) && leftoverName(it->path().filename().string())) {
            it.disable_recursion_pending();
        }
        if (!fs::is_regular_file(type) || it->path().extension() != ".mesh") continue;
        const auto path = it->path();
        const auto time = modified(path);
        const auto bytes = fs::file_size(path, error);
        if (error || !time) {
            error.clear();
            continue;
        }
        auto lock = fs::path(path.string() + ".lock");
        if (const auto cell = noaaCell(path.filename().string())) {
            lock = cacheDirectory / "noaa" / (*cell + ".zip.lock");
        } else if (path.parent_path().filename().string().starts_with("archive-")) {
            lock = path.parent_path().string() + ".lock";
        }
        result.retainedBytes += bytes;
        entries.push_back({path, std::move(lock), *time, bytes});
    }
    if (stop.stop_requested()) return {};
    std::ranges::sort(entries, {}, [](const Candidate& entry) { return std::tie(entry.time, entry.path); });
    for (const auto& entry : entries) {
        if (result.retainedBytes <= limit || stop.stop_requested()) break;
        const int descriptor = chart::platform::open(entry.lock, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0666);
        if (descriptor < 0) continue;
        chart::platform::FileInfo held{}, current{};
        if (chart::platform::flock(descriptor, LOCK_EX | LOCK_NB) == 0 && chart::platform::fstat(descriptor, &held) == 0 &&
            chart::platform::lstat(entry.lock, &current) == 0 && held.st_ino == current.st_ino &&
            held.st_dev == current.st_dev && modified(entry.path) == entry.time && !stop.stop_requested() &&
            fs::remove(entry.path, error)) {
            result.retainedBytes -= entry.bytes;
            ++result.removed.entries;
            result.removed.bytes += entry.bytes;
        }
        chart::platform::close(descriptor);
    }
    result.overBudget = result.retainedBytes > limit;
    return result;
}

namespace {

struct ChartCacheBytes {
    std::uintmax_t total{};
    std::uintmax_t meshes{};
    std::uintmax_t rasterTiles{};

    [[nodiscard]] std::uintmax_t disposable() const { return meshes + rasterTiles; }
};

ChartCacheBytes chartCacheBytes(const fs::path& cacheDirectory, std::stop_token stop) {
    ChartCacheBytes usage;
    std::set<std::pair<chart::platform::Device, chart::platform::Inode>> linked;
    std::error_code error;
    enum { other, meshes, rasterTiles } area = other;
    for (fs::recursive_directory_iterator it(cacheDirectory, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end && !stop.stop_requested(); it.increment(error)) {
        if (it.depth() == 0) {
            const auto name = it->path().filename();
            area = name == "meshes" ? meshes : name == rasterTileCacheDirectory ? rasterTiles : other;
        }
        // The listing usually has the file types already.
        std::error_code ignored;
        if (!it->is_symlink(ignored) && it->is_directory(ignored)) continue;
        chart::platform::FileInfo info{};
        if (chart::platform::lstat(it->path(), &info) != 0 || !S_ISREG(info.st_mode)) continue;
        const auto bytes = static_cast<std::uintmax_t>(info.st_size);
        if (info.st_nlink <= 1 || linked.emplace(info.st_dev, info.st_ino).second) usage.total += bytes;
        // The eviction routines account for each disposable path. The total
        // footprint above counts hard links to the same file only once.
        if (area == meshes && it->path().extension() == ".mesh") usage.meshes += bytes;
        if (area == rasterTiles && it->path().extension() == ".tile") usage.rasterTiles += bytes;
    }
    return usage;
}

} // namespace

ChartCacheQuota trimChartCacheToBudget(const fs::path& cacheDirectory, std::uintmax_t limit, std::stop_token stop) {
    if (stop.stop_requested()) return {};
    auto usage = chartCacheBytes(cacheDirectory, stop);
    const auto before = usage.total;
    ChartCacheQuota result;
    if (!stop.stop_requested() && usage.disposable() > limit && usage.rasterTiles != 0) {
        const auto excess = std::min(usage.rasterTiles, usage.disposable() - limit);
        const auto raster = pruneRasterTileCache(cacheDirectory, usage.rasterTiles - excess, {}, stop);
        result.removed.entries += raster.entries;
        if (raster.entries && !stop.stop_requested()) usage = chartCacheBytes(cacheDirectory, stop);
    }
    if (!stop.stop_requested() && usage.disposable() > limit && usage.meshes != 0) {
        const auto meshes = trimPreparedCharts(cacheDirectory, limit - std::min(limit, usage.rasterTiles), stop);
        result.removed.entries += meshes.removed.entries;
        if (meshes.removed.entries && !stop.stop_requested()) usage = chartCacheBytes(cacheDirectory, stop);
    }
    if (stop.stop_requested()) return result;
    result.removed.bytes = before - std::min(before, usage.total);
    result.retainedBytes = usage.total;
    result.overBudget = usage.disposable() > limit;
    return result;
}

CachePruneResult pruneCache(const fs::path& cacheDirectory, Clock::time_point now) {
    std::error_code error;
    if (!fs::is_directory(cacheDirectory, error)) return {};
    const auto activity = cacheDirectory / activityName;
    auto days = readActivity(activity);
    const auto today = dayNumber(now);
    if (!std::ranges::binary_search(days, today)) {
        days.push_back(today);
        std::ranges::sort(days);
    }
    if (days.size() > activeDays) days.erase(days.begin(), days.end() - activeDays);
    writeActivity(activity, days);

    // Uses are marked at most once a day.
    std::optional<Clock::time_point> unusedBefore;
    if (days.size() == activeDays) {
        unusedBefore = Clock::time_point(std::chrono::days(days.front()) - std::chrono::days(1));
    }

    Pruner pruner(now, unusedBefore);
    pruner.leftovers(cacheDirectory);
    pruner.leftovers(cacheDirectory / worldReliefCacheDirectory);
    pruner.meshes(cacheDirectory / "meshes");
    for (const auto& entry : fs::directory_iterator(cacheDirectory, error)) {
        const auto name = entry.path().filename().string();
        if (name.starts_with("relief-enc-")) pruner.entriesOf(entry.path());
    }
    pruner.entriesOf(cacheDirectory / "fingerprints");
    pruner.entriesOf(cacheDirectory / "portrayal", versionedPortrayalFile);
    pruner.downloads(cacheDirectory / "noaa");
    pruner.generations(cacheDirectory);
    auto result = pruner.result();
    const auto raster = pruneRasterTileCache(cacheDirectory, std::numeric_limits<std::uintmax_t>::max(), unusedBefore);
    result.entries += raster.entries;
    result.bytes += raster.bytes;
    return result;
}

std::optional<CachePruneResult> pruneCacheOncePerDay(const fs::path& cacheDirectory) {
    const auto days = readActivity(cacheDirectory / activityName);
    if (std::ranges::binary_search(days, dayNumber(Clock::now()))) return std::nullopt;
    return pruneCache(cacheDirectory);
}

} // namespace chart
