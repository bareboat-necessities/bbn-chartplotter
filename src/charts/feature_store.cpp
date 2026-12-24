/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/writer_queue.hpp"
#include "platform/files.hpp"
#include <iostream>
#include <syncstream>

namespace chart::feature_store_detail {

ReadStatements::ReadStatements() : Pool(limit) {}

// Sizes read from the cache must be validated before multiplication or
// addition, including the expanded cost of encoded IDs and linked geometry.
std::size_t recordWorkspace(const Statement& row, std::size_t bytes, std::initializer_list<std::size_t> factors) {
    int column = 0;
    for (const auto factor : factors) {
        const auto value = row.integer(column++);
        if (value < 0 || static_cast<std::uint64_t>(value) >
                (std::numeric_limits<std::size_t>::max() - bytes) / factor) invalidModel();
        bytes += static_cast<std::size_t>(value) * factor;
    }
    return bytes;
}

sqlite3_int64 scalar(sqlite3* db, const char* sql) {
    const Statement statement(db, sql);
    return statement.row() ? statement.integer(0) : 0;
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("Chart feature operation canceled");
}

} // namespace chart::feature_store_detail

namespace chart {

using namespace feature_store_detail;

FeatureStore::Impl::~Impl() {
    if (profile && (encoded || streamed)) {
        std::osyncstream(std::clog) << "Feature writer | " << encoded << " encoded, " << streamed
            << " streamed | summed ms encoding " << encodeNs / 1000000 << " queue/lock " << queueNs / 1000000
            << " SQL and streaming " << writeNs / 1000000 << " including R-tree " << spatialNs / 1000000
            << " FTS " << textNs / 1000000 << " | commit " << commitNs / 1000000 << '\n';
    }
}

FeatureStore::Impl::Impl(const std::filesystem::path& path, Mode mode, const Options& options, bool exactVersionsOnly,
                         sqlite3_int64 created)
    : resources(options.resources), pageCacheKiB(options.pageCacheKiB) {
    // Include a frozen dictionary, retained lookup programs, the writer's
    // bounded extension map and its one previous OSea attribute stream.
    const auto overhead = ReadStatements::limit + Extensions::capacity +
        (mode == Mode::readOnly ? 0 : 192 * 1024);
    if (options.pageCacheKiB == 0 || options.pageCacheKiB > std::numeric_limits<int>::max() ||
        options.pageCacheKiB > (std::numeric_limits<std::size_t>::max() - overhead) / 1024) {
        throw std::invalid_argument("SQLite page cache must be a positive number of KiB");
    }
    if (resources) {
        auto charge = resources->tryReserve(ResourceKind::featureIndex, options.pageCacheKiB * 1024 + overhead);
        if (!charge) throw ResourcePressure("Chart feature SQLite page cache");
        pageCache = std::move(*charge);
    }
    if (mode == Mode::readWrite && path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path());
    }
    const int flags = mode == Mode::readOnly ? SQLITE_OPEN_READONLY :
        SQLITE_OPEN_READWRITE | (mode == Mode::readWrite ? SQLITE_OPEN_CREATE : 0);
    // Public operations serialize this connection with mutex. Record replays
    // open an independent connection owned by their calling thread.
    database = sqlite::open(chart::platform::narrow(path).c_str(), flags | SQLITE_OPEN_NOMUTEX, "Open chart feature database " + path.string());
    auto* handle = database.get();
    sqlite3_busy_timeout(handle, 2000);
    if (!options.inventory.empty() && mode == Mode::readWrite) {
        reserveInventoryCache();
    }
    initialize(handle, mode, options.inventory.empty() ? options.inventory : std::filesystem::canonical(options.inventory),
               options.shards, created);
    execute(handle, ("PRAGMA cache_size = -" + std::to_string(options.pageCacheKiB)).c_str());
    const auto version = scalar(handle, "PRAGMA user_version");
    admitted = {version >= boundarySchemaVersion, version == schemaVersion, version == schemaVersion};
    // During bulk imports many cells update the same R-tree and FTS
    // pages. Let one checkpoint cover more versions of these hot pages.
    // The WAL remains FULL synchronous at every transaction commit.
    if (mode == Mode::readWrite && options.pageCacheKiB >= 16 * 1024) {
        // At the default 4 KiB page size allow up to 256 MiB between
        // checkpoints. Reuse the WAL, without expanding the pager cache.
        execute(handle, "PRAGMA wal_autocheckpoint = 65536");
    } else if (mode == Mode::readWrite && options.checkpointPages) {
        checkpointPages = options.checkpointPages;
        execute(handle, ("PRAGMA wal_autocheckpoint = " + std::to_string(checkpointPages)).c_str());
    }
    execute(handle, "PRAGMA temp_store = FILE");
    if (exactVersionsOnly) return;
    if (!loadBinding()) setDatasetView(handle, false);
    else attachInventory();
    profile = options.profile;
    if (options.parallelEncoding && mode == Mode::readWrite)
        writer = std::make_unique<FeatureWriter>([this] { settle(); });
}

void FeatureStore::Impl::reserveInventoryCache() {
    if (resources && !inventoryCache.bytes()) {
        auto charge = resources->tryReserve(ResourceKind::featureIndex, 256 * 1024);
        if (!charge) throw ResourcePressure("Attached generation inventory SQLite page cache");
        inventoryCache = std::move(*charge);
    }
}

bool FeatureStore::Impl::loadBinding() {
    const auto binding = readBinding(database.get());
    if (!binding) return false;
    inventoryPath = *binding;
    return true;
}

void FeatureStore::Impl::attachInventory() {
    reserveInventoryCache();
    auto* db = database.get();
    if (!std::filesystem::is_regular_file(inventoryPath)) {
        throw std::runtime_error("Chart generation inventory is unavailable: " + inventoryPath.string());
    }
    const Statement attach(db, "ATTACH DATABASE ?1 AS generation_inventory");
    attach.bind(1, platform::utf8(inventoryPath));
    attach.run();
    checkInventoryVersion(db, "PRAGMA generation_inventory.user_version");
    execute(db, "PRAGMA generation_inventory.cache_size=-256");
    setDatasetView(db, true);
    attached = true;
}

FeatureStore::Revision FeatureStore::Impl::revision() const {
    auto* db = database.get();
    return {scalar(db, "PRAGMA main.data_version"),
        attached ? scalar(db, "PRAGMA generation_inventory.data_version") : -1,
        sqlite3_total_changes64(db)};
}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode)
    : FeatureStore(database, mode, Options{}) {}

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options)
    : FeatureStore(database, mode, std::move(options), 0) {}

FeatureStore::~FeatureStore() = default;

FeatureStore::Revision FeatureStore::revision() const {
    if (!shards_.empty()) {
        Revision result{};
        for (const auto& shard : shards_) {
            const auto rev = shard->revision();
            result.data += rev.data;
            result.inventory += rev.inventory;
            result.writes += rev.writes;
        }
        return result;
    }
    const std::lock_guard lock(impl_->mutex);
    return impl_->revision();
}

} // namespace chart
