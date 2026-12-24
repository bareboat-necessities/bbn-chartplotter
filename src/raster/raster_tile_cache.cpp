/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "raster/raster_tile_cache.hpp"

#include "cache/source_fingerprint.hpp"
#include "charts/dataset_generation.hpp"
#include "cache/cache_file.hpp"
#include "util/xxhash64.hpp"
#include "util/zstd_codec.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <zstd.h>

#include <algorithm>
#include <bit>
#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <list>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace chart {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
using RasterTilePtr = std::shared_ptr<const ChartRasterTile>;

constexpr std::size_t shardCount = 32;
constexpr std::size_t shardBytes = 8U << 20;
constexpr std::size_t shardEntries = 192;
// Leave room for active pages, other providers and temporary decode buffers.
// Two adjacent zoom levels of a three-sheet harbour quilt use about 51 MiB.
std::size_t decodedTileBudget(const ResourceManager* resources) {
    if (!resources) return 64U << 20;
    const auto budget = resources->snapshot().budget;
    const auto resident = budget.cpuBytes - std::min(budget.cpuBytes, budget.temporaryBytes);
    auto bytes = std::min<std::size_t>(128U << 20, resident / 4);
    if (budget.sharedBytes) bytes = std::min(bytes, budget.sharedBytes / 12);
    return bytes;
}
constexpr std::size_t residentEntries = 512;
constexpr std::size_t pendingLimit = 8U << 20;
constexpr std::size_t pendingEntries = 16;
constexpr unsigned maxTileEdge = 1024;
constexpr std::size_t codecHeadroom = 2U << 20;
// Checking the quota visits every file of the cache, which takes seconds on a
// cold SD card. Start after the first view is up and let the card spend only a
// small part of its time on this. In between, count the bytes written.
constexpr auto quotaTrimInterval = std::chrono::seconds(15);
constexpr int quotaTrimSpacing = 20;
constexpr std::uintmax_t quotaRecountBytes = 32U << 20;

constexpr std::array magic{'B', 'B', 'N', 'R', 'T', '0', '1', '\n'};
constexpr std::string_view keyVersion = "raster-tile-v1\n";
constexpr std::string_view tileExtension = ".tile";

struct TileHeader {
    std::array<char, 8> magic;
    std::array<char, 64> key;
    std::uint64_t checksum{};
    Bounds interior, padded;
    std::uint32_t width{}, height{};
};
// Tiles are copied between installations. Every supported target is
// little-endian and lays this header out without padding.
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(TileHeader) == 152);

bool validTileGeometry(Bounds interior, Bounds padded, unsigned width, unsigned height) {
    return width && width <= maxTileEdge && height && height <= maxTileEdge &&
        interior.valid() && interior.west < interior.east && interior.south < interior.north &&
        padded.valid() && padded.contains(interior);
}

std::size_t pixelBytes(unsigned width, unsigned height) {
    return std::size_t{width} * height * 4;
}

std::string tileId(const RasterTileKey& key) {
    const auto generation = key.generation.filename().generic_string();
    if (generation.empty() || generation.size() > 256 || key.x < 0 || key.y < 0) return {};
    auto source = std::string(keyVersion);
    // The generation name is the immutable package fingerprint. Keep
    // original tiles reusable and version each reconstruction independently.
    switch (key.scaling) {
    case RasterScaling::original: break;
    case RasterScaling::smooth: source += "kap-smooth-v4\n"; break;
    case RasterScaling::detail: source += "kap-detail-v4\n"; break;
    }
    source += generation + '\n' + std::to_string(key.level) + ',' + std::to_string(key.x) + ',' + std::to_string(key.y);
    return fingerprintSources({}, {}, source);
}

std::uint64_t pixelChecksum(std::span<const std::uint8_t> rgba) {
    Xxh64 digest;
    digest.add(rgba.data(), rgba.size());
    return digest.value();
}

std::string shardName(unsigned index) {
    constexpr std::string_view digits = "0123456789abcdef";
    return {digits[index >> 4], digits[index & 15]};
}

fs::path tilePath(const fs::path& directory, const std::string& id) {
    unsigned prefix{};
    std::from_chars(id.data(), id.data() + 2, prefix, 16);
    return directory / shardName(prefix % shardCount) / (id + std::string(tileExtension));
}

bool matches(const ChartRasterTile& tile, Bounds interior, Bounds padded, unsigned width, unsigned height) {
    return tile.bounds == interior && tile.raster.bounds == padded &&
        tile.raster.width == width && tile.raster.height == height;
}

struct DiskEntry {
    fs::path path;
    std::uintmax_t bytes{};
    bool unfinished{};
    fs::file_time_type time{};
};

// Disposable cache operations skip a shard held by another process.
class ShardLock {
public:
    explicit ShardLock(const fs::path& shard, std::stop_token stop = {}) {
        if (stop.stop_requested()) return;
        const auto path = shard / ".writer.lock";
        const int opened = chart::platform::open(path, O_CREAT | O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
        if (opened < 0) return;
        chart::platform::FileInfo held {}, current {};
        if (chart::platform::flock(opened, LOCK_EX | LOCK_NB) == 0 && chart::platform::fstat(opened, &held) == 0 && S_ISREG(held.st_mode) &&
            chart::platform::lstat(path, &current) == 0 && held.st_dev == current.st_dev && held.st_ino == current.st_ino &&
            !stop.stop_requested()) {
            descriptor = opened;
        } else {
            chart::platform::close(opened);
        }
    }

    ~ShardLock() { if (descriptor >= 0) chart::platform::close(descriptor); }
    ShardLock(const ShardLock&) = delete;
    ShardLock& operator=(const ShardLock&) = delete;
    explicit operator bool() const { return descriptor >= 0; }

private:
    int descriptor{-1};
};

bool cacheDirectoryExists(const fs::path& directory) {
    std::error_code error;
    return fs::is_directory(fs::symlink_status(directory, error));
}

std::vector<DiskEntry> shardFiles(const fs::path& shard, std::stop_token stop = {}) {
    std::vector<DiskEntry> entries;
    if (!cacheDirectoryExists(shard)) return entries;
    std::error_code error;
    for (fs::directory_iterator item(shard, error), end;
         !error && item != end && !stop.stop_requested(); item.increment(error)) {
        const auto& path = item->path();
        const bool staged = path.filename().string().starts_with(stagedFilePrefix);
        if (!staged && (path.extension() != tileExtension || !datasetGenerationFingerprint(path.stem().string()))) {
            continue;
        }
        // The listing usually has the file types already.
        std::error_code entryError;
        if (item->is_symlink(entryError) || !item->is_regular_file(entryError)) continue;
        const auto bytes = item->file_size(entryError);
        if (!entryError) entries.push_back({path, bytes, staged});
    }
    return entries;
}

// Only eviction needs the times, and each one is another lookup on disk.
void oldestFirst(std::vector<DiskEntry>& entries) {
    std::erase_if(entries, [](DiskEntry& entry) {
        std::error_code error;
        if (!entry.path.empty()) entry.time = fs::last_write_time(entry.path, error);
        return entry.path.empty() || error;
    });
    std::ranges::sort(entries, {}, [](const DiskEntry& entry) { return std::tie(entry.time, entry.path); });
}

bool makeSpace(const fs::path& path, std::size_t bytes) {
    if (bytes > shardBytes) return false;
    auto entries = shardFiles(path.parent_path());
    std::uintmax_t used{};
    std::size_t count{};
    std::optional<std::uintmax_t> replacement;
    for (auto& entry : entries) {
        std::error_code ignored;
        // Holding the shard lock excludes any live writer of a staging file.
        if (entry.unfinished && fs::remove(entry.path, ignored)) {
            entry.path.clear();
        } else {
            used += entry.bytes;
            ++count;
            if (entry.path == path) replacement = entry.bytes;
        }
    }
    const auto fits = [&] { return used <= shardBytes - bytes && count + !replacement <= shardEntries; };
    if (fits()) return true;
    oldestFirst(entries);
    for (const auto& entry : entries) {
        std::error_code ignored;
        if (entry.path != path && fs::remove(entry.path, ignored)) {
            used -= entry.bytes;
            --count;
            if (fits()) return true;
        }
    }
    // A large corrupt entry can prevent its replacement from being staged.
    std::error_code ignored;
    return replacement && used - *replacement <= shardBytes - bytes && fs::remove(path, ignored);
}

} // namespace

CachePruneResult pruneRasterTileCache(const fs::path& cacheDirectory, std::uintmax_t limit,
    std::optional<std::chrono::system_clock::time_point> unusedBefore, std::stop_token stop) {
    const auto directory = cacheDirectory / rasterTileCacheDirectory;
    CachePruneResult result;
    if (stop.stop_requested() || !cacheDirectoryExists(directory)) return result;
    std::vector<DiskEntry> entries;
    std::uintmax_t total{};
    for (unsigned shard = 0; shard < shardCount && !stop.stop_requested(); ++shard) {
        for (auto& entry : shardFiles(directory / shardName(shard), stop)) {
            total += entry.bytes;
            entries.push_back(std::move(entry));
        }
    }
    if (stop.stop_requested() || (total <= limit && !unusedBefore)) return result;
    oldestFirst(entries);
    std::set<fs::path> busyShards;
    for (const auto& entry : entries) {
        const bool expired = unusedBefore && std::chrono::clock_cast<std::chrono::system_clock>(entry.time) < *unusedBefore;
        if (stop.stop_requested() || (total <= limit && !expired)) break;
        const auto shard = entry.path.parent_path();
        if (busyShards.contains(shard)) continue;
        const ShardLock lock(shard);
        if (!lock) {
            busyShards.insert(shard);
            continue;
        }
        std::error_code error;
        // A concurrent hit can refresh the timestamp, or a writer may
        // already have republished the same key after enumeration.
        if (fs::last_write_time(entry.path, error) != entry.time || error || stop.stop_requested()) continue;
        if (fs::remove(entry.path, error)) {
            total -= entry.bytes;
            result.bytes += entry.bytes;
            ++result.entries;
        }
    }
    return result;
}

struct RasterTileCache::Impl {
    struct Entry {
        std::string id;
        RasterTilePtr tile;
        RasterPass pass{};
    };

    explicit Impl(const fs::path& cache, const ResourceManager* manager, WorkerPool* workers)
        : directory(cache.empty() ? fs::path{} : cache / rasterTileCacheDirectory),
          resources(manager ? std::optional(*manager) : std::nullopt), readers(manager, workers),
          residentLimit(decodedTileBudget(manager)) {}

    // jthread requests stop and joins while the shared state is still alive.
    ~Impl() = default;

    // The caller holds mutex for the queue and the resident list.
    bool available(std::size_t bytes) const {
        return pending.size() < pendingEntries && pendingBytes <= pendingLimit - bytes;
    }

    void enqueue(std::string id, const RasterTilePtr& tile, RasterPass pass) {
        if (!writer.joinable()) writer = std::jthread([this](std::stop_token stop) { writerLoop(stop); });
        pending.push_back({std::move(id), tile, pass});
        pendingBytes += tile->raster.rgba.size();
        changed.notify_all();
    }

    RasterTilePtr findResident(const std::string& id, Bounds interior, Bounds padded, unsigned width, unsigned height,
                               RasterPass pass) {
        const auto found = byId.find(id);
        if (found == byId.end() || !matches(*found->second->tile, interior, padded, width, height)) return {};
        resident.splice(resident.begin(), resident, found->second);
        auto& hit = resident.front();
        // Avoid compressing, publishing and scanning the quota for strips
        // that the camera never visits. Promote at most once on demand.
        if (hit.pass == RasterPass::readAhead && pass != RasterPass::readAhead &&
            !directory.empty() && available(hit.tile->raster.rgba.size())) {
            enqueue(id, hit.tile, pass);
            hit.pass = pass;
        }
        return hit.tile;
    }

    void retain(const std::string& id, const RasterTilePtr& tile, RasterPass pass = RasterPass::display) {
        const auto found = byId.find(id);
        if (found != byId.end()) {
            residentBytes -= found->second->tile->raster.rgba.size();
            const auto old = found->second;
            byId.erase(found);
            resident.erase(old);
        }
        const auto bytes = tile->raster.rgba.size();
        if (bytes > residentLimit) return;
        while (!resident.empty() && (residentBytes > residentLimit - bytes || resident.size() >= residentEntries)) {
            residentBytes -= resident.back().tile->raster.rgba.size();
            byId.erase(resident.back().id);
            resident.pop_back();
        }
        resident.push_front({id, tile, pass});
        try {
            byId.emplace(resident.front().id, resident.begin());
        } catch (...) {
            resident.pop_front();
            throw;
        }
        residentBytes += bytes;
    }

    void clear() {
        {
            const std::lock_guard lock(mutex);
            byId.clear();
            resident.clear();
            residentBytes = 0;
            if (std::ranges::find(pending, RasterPass::prepare, &Entry::pass) != pending.end()) preparationFailed = true;
            pending.clear();
            pendingBytes = writingBytes;
        }
        changed.notify_all();
        readers.clear();
    }

    RasterTilePtr read(const std::string& id, Bounds interior, Bounds padded, unsigned width, unsigned height,
                       bool filtered, std::stop_token stop) {
        const auto path = tilePath(directory, id);
        std::error_code error;
        if (!fs::is_regular_file(fs::symlink_status(path, error))) return {};
        const auto sourceBytes = fs::file_size(path, error);
        const auto bytes = pixelBytes(width, height);
        const auto bound = ZSTD_compressBound(bytes) + sizeof(TileHeader);
        if (error || sourceBytes > bound || sourceBytes <= sizeof(TileHeader)) return {};

        auto temporary = resources ? resources->tryReserve(ResourceKind::decompression, bound + codecHeadroom)
                                   : std::optional<ResourceReservation>(std::in_place);
        auto memory = resources ? resources->tryReserve(ResourceKind::decodedChart, bytes)
                                : std::optional<ResourceReservation>(std::in_place);
        if (!temporary || !memory || stop.stop_requested()) return {};
        const auto content = readWholeFile(path, bound);
        if (stop.stop_requested() || content.size() <= sizeof(TileHeader)) return {};
        TileHeader header{};
        std::memcpy(&header, content.data(), sizeof(header));
        if (header.magic != magic || !std::ranges::equal(header.key, id) || header.width != width ||
            header.height != height || header.interior != interior || header.padded != padded) return {};
        auto rgba = zstdDecompress(std::span{content}.subspan(sizeof(TileHeader)), bytes);
        if (stop.stop_requested() || pixelChecksum(rgba) != header.checksum) return {};
        markCacheEntryUsed(path);
        return std::make_shared<ChartRasterTile>(ChartRasterTile{
            {padded, width, height, std::move(rgba)}, interior,
            std::make_shared<ResourceReservation>(std::move(*memory)), filtered});
    }

    // Returns the size of the stored tile, or zero.
    std::size_t write(const Entry& entry, std::stop_token stop) {
        if (stop.stop_requested()) return 0;
        const auto& tile = *entry.tile;
        const auto& raster = tile.raster;
        const auto bytes = raster.rgba.size();
        const auto bound = ZSTD_compressBound(bytes);
        auto temporary = resources
            ? resources->tryReserve(ResourceKind::decompression, bound + codecHeadroom, Priority::nearbyChart)
            : std::optional<ResourceReservation>(std::in_place);
        if (!temporary) return 0;
        const auto content = zstdCompress(raster.rgba, 1);
        if (stop.stop_requested()) return 0;
        auto disk = resources
            ? resources->tryReserve(ResourceKind::disk, sizeof(TileHeader) + content.size(), Priority::nearbyChart)
            : std::optional<ResourceReservation>(std::in_place);
        if (!disk) return 0;
        TileHeader header{magic, {}, pixelChecksum(raster.rgba), tile.bounds, raster.bounds, raster.width, raster.height};
        std::ranges::copy(entry.id, header.key.begin());
        const auto path = tilePath(directory, entry.id);
        fs::create_directories(directory);
        if (!cacheDirectoryExists(directory)) return 0;
        fs::create_directory(path.parent_path());
        if (!cacheDirectoryExists(path.parent_path())) return 0;
        const ShardLock lock(path.parent_path(), stop);
        if (!lock || !makeSpace(path, sizeof(header) + content.size()) || stop.stop_requested()) return 0;
        publishFile(path, {std::span(reinterpret_cast<const std::uint8_t*>(&header), sizeof(header)), content});
        return sizeof(header) + content.size();
    }

    // Only the writer thread uses the two counters.
    void enforceQuota() {
        try {
            const auto limit = resources->snapshot().budget.diskBytes;
            if (countedBytes && writtenBytes <= quotaRecountBytes && *countedBytes + writtenBytes <= limit) {
                resources->observeDiskCache(*countedBytes + writtenBytes);
                return;
            }
            countedBytes.reset();
            const auto quota = trimChartCacheToBudget(directory.parent_path(), limit);
            countedBytes = quota.retainedBytes;
            writtenBytes = 0;
            resources->observeDiskCache(quota.retainedBytes);
            resources->recordEvictions(quota.removed.entries);
        } catch (const std::exception&) {
            // Optional cache maintenance is best effort.
        }
    }

    void writerLoop(std::stop_token stop) {
        std::unique_lock lock(mutex);
        Clock::time_point trimAt, nextTrim;
        const auto work = [&] { return !pending.empty() || (quotaDirty && flushing); };
        while (!stop.stop_requested()) {
            if (quotaDirty) changed.wait_until(lock, stop, trimAt, work);
            else changed.wait(lock, stop, work);
            if (stop.stop_requested()) break;
            if (quotaDirty && (Clock::now() >= trimAt || (flushing && pending.empty()))) {
                lock.unlock();
                const auto start = Clock::now();
                enforceQuota();
                const auto end = Clock::now();
                nextTrim = end + quotaTrimSpacing * (end - start);
                lock.lock();
                quotaDirty = false;
                changed.notify_all();
                continue;
            }
            if (pending.empty()) continue;
            auto entry = std::move(pending.front());
            pending.pop_front();
            writingBytes = entry.tile->raster.rgba.size();
            lock.unlock();
            std::size_t published = 0;
            try {
                published = write(entry, stop);
                writtenBytes += published;
            } catch (const std::exception&) {
                // Failed writes leave the computed tile available to callers.
            }
            entry.tile.reset();
            lock.lock();
            pendingBytes -= writingBytes;
            writingBytes = 0;
            if (!published && entry.pass == RasterPass::prepare) preparationFailed = true;
            if (published && resources && !quotaDirty) {
                quotaDirty = true;
                trimAt = std::max<Clock::time_point>(Clock::now() + quotaTrimInterval, nextTrim);
            }
            changed.notify_all();
        }
        // Skip queued work on shutdown but account for tiles already published.
        pending.clear();
        pendingBytes = 0;
        if (quotaDirty) {
            lock.unlock();
            enforceQuota();
        }
    }

    fs::path directory;
    std::optional<ResourceManager> resources;
    BsbReaderCache readers;
    const std::size_t residentLimit;
    std::mutex mutex;
    std::condition_variable_any changed;
    std::list<Entry> resident;
    // Each key borrows the immutable digest in its list node. Splicing
    // preserves the address. Always remove the key before freeing its node.
    std::unordered_map<std::string_view, std::list<Entry>::iterator> byId;
    std::deque<Entry> pending;
    std::size_t residentBytes{}, pendingBytes{}, writingBytes{};
    bool quotaDirty{}, flushing{}, preparationFailed{};
    // The size of the whole cache at the last check, and tiles stored since.
    std::optional<std::uintmax_t> countedBytes;
    std::uintmax_t writtenBytes{};
    std::jthread writer;
};

RasterTileCache::RasterTileCache(const fs::path& cacheDirectory, const ResourceManager* resources,
                                 WorkerPool* workers)
    : impl_(std::make_unique<Impl>(cacheDirectory, resources, workers)) {}

RasterTileCache::~RasterTileCache() = default;

RasterTilePtr RasterTileCache::lookup(const RasterTileKey& key, Bounds interior, Bounds padded, unsigned width,
                             unsigned height, std::stop_token stop, RasterPass pass) {
    if (!validTileGeometry(interior, padded, width, height) || stop.stop_requested()) return {};
    try {
        const auto id = tileId(key);
        if (id.empty()) return {};
        // A viewer can retain a tile even when its write failed or was
        // skipped. Only a disk hit can satisfy explicit preparation.
        if (pass == RasterPass::prepare) {
            if (impl_->directory.empty()) return {};
            return impl_->read(id, interior, padded, width, height, key.scaling != RasterScaling::original, stop);
        }
        RasterTilePtr resident;
        {
            const std::lock_guard lock(impl_->mutex);
            resident = impl_->findResident(id, interior, padded, width, height, pass);
        }
        if (stop.stop_requested()) return {};
        const bool pressured = impl_->resources && impl_->resources->snapshot().pressured();
        if (pressured) impl_->clear();
        if (resident) return resident;
        if (impl_->directory.empty()) return {};
        const auto tile = impl_->read(id, interior, padded, width, height, key.scaling != RasterScaling::original, stop);
        if (!tile || stop.stop_requested()) return {};
        if (!pressured) {
            const std::lock_guard lock(impl_->mutex);
            if (auto same = impl_->findResident(id, interior, padded, width, height, pass)) return same;
            impl_->retain(id, tile);
        }
        return tile;
    } catch (const std::exception&) {
        return {};
    }
}

RasterTilePtr RasterTileCache::remember(const RasterTileKey& key, RasterTilePtr tile,
                                        RasterPass pass, std::stop_token stop) {
    const bool preparation = pass == RasterPass::prepare;
    const auto skipped = [&] {
        if (preparation && !stop.stop_requested()) {
            const std::lock_guard lock(impl_->mutex);
            impl_->preparationFailed = true;
        }
        return tile;
    };
    if (!tile || tile->filtered != (key.scaling != RasterScaling::original) ||
        !validTileGeometry(tile->bounds, tile->raster.bounds, tile->raster.width, tile->raster.height) ||
        tile->raster.rgba.size() != pixelBytes(tile->raster.width, tile->raster.height)) return skipped();
    if (!preparation && impl_->resources && impl_->resources->snapshot().pressured()) {
        impl_->clear();
        return tile;
    }
    try {
        auto id = tileId(key);
        if (id.empty() || (preparation && impl_->directory.empty())) return skipped();
        std::unique_lock lock(impl_->mutex);
        if (!preparation) {
            if (auto same = impl_->findResident(id, tile->bounds, tile->raster.bounds,
                                                tile->raster.width, tile->raster.height, pass)) return same;
            impl_->retain(id, tile, pass);
            if (impl_->directory.empty() || pass == RasterPass::readAhead) return tile;
        }
        const auto available = [&] { return impl_->available(tile->raster.rgba.size()); };
        if (preparation) {
            if (!impl_->changed.wait(lock, stop, available) || stop.stop_requested()) return tile;
        } else if (!available()) return tile;
        impl_->enqueue(std::move(id), tile, pass);
    } catch (const std::exception&) {
        return skipped();
    }
    return tile;
}

std::optional<BsbWindow> RasterTileCache::readWindow(const fs::path& panel, Bounds bounds, unsigned width,
                                                    unsigned height, std::stop_token stop,
                                                    RasterScaling scaling) {
    return impl_->readers.readWindow(panel, bounds, width, height, stop, scaling);
}

double RasterTileCache::minimumProjectedMetresPerPixel(const fs::path& panel, std::stop_token stop) {
    return impl_->readers.minimumProjectedMetresPerPixel(panel, stop);
}

bool RasterTileCache::flushWrites() {
    std::unique_lock lock(impl_->mutex);
    impl_->flushing = true;
    impl_->changed.notify_all();
    impl_->changed.wait(lock, [&] { return impl_->pendingBytes == 0 && !impl_->quotaDirty; });
    impl_->flushing = false;
    return !std::exchange(impl_->preparationFailed, false);
}

} // namespace chart
