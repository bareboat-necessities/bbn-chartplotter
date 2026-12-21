/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/writer_queue.hpp"
#include "charts/spatial_partition.hpp"
#include "util/xxhash64.hpp"
#include <unordered_set>

namespace chart {

using namespace feature_store_detail;

FeatureStore::FeatureStore(const std::filesystem::path& database, Mode mode, Options options, std::int64_t created) {
    if (!options.shards || options.shards > 8) throw std::invalid_argument("Invalid feature shard count");
    auto root = options;
    if (options.shards > 1 && !std::filesystem::exists(database)) {
        root.pageCacheKiB = std::min<std::size_t>(128, options.pageCacheKiB);
        root.parallelEncoding = false;
    }
    impl_ = std::make_unique<Impl>(database, mode, root, false, created ? created : schemaVersion);
    auto* db = impl_->database.get();
    if (!scalar(db, "SELECT EXISTS(SELECT 1 FROM sqlite_schema WHERE name='feature_layout')")) return;
    const auto count = scalar(db, "SELECT count FROM feature_layout");
    if (count < 2 || count > 8) throw std::runtime_error("Invalid feature layout");
    if (mode == Mode::readWrite && !options.regions.empty()) {
        Transaction lock(db, false);
        execute(db, "UPDATE main.feature_layout SET count=count WHERE 0");
        std::vector<double> load(count);
        const Statement existing(db, "SELECT shard,sum(weight) FROM feature_route GROUP BY shard");
        while (existing.row()) load.at(existing.integer(0)) = existing.integer(1);
        std::vector<FeatureRegion> pending;
        std::unordered_set<std::string> seen;
        const Statement known(db, "SELECT 1 FROM feature_route WHERE cell=?1");
        for (const auto& c : options.regions) {
            if (!seen.insert(c.key).second) continue;
            known.bind(1, c.key);
            if (!known.row()) pending.push_back(c);
            known.reset();
        }
        const Statement insert(db, "INSERT INTO feature_route VALUES(?1,?2,?3)");
        partitionFeatures(std::move(pending), std::move(load), [&](const auto& c, unsigned shard) {
            insert.bind(1, c.key);
            insert.bind(2, static_cast<sqlite3_int64>(shard));
            insert.bind(3, static_cast<sqlite3_int64>(c.weight));
            insert.run();
        });
        lock.commit();
    }
    impl_->writer.reset();
    execute(db, "PRAGMA cache_size=-128");
    if (impl_->pageCacheKiB > 128 && impl_->pageCache.bytes()) {
        impl_->pageCache.shrink(impl_->pageCache.bytes() - (impl_->pageCacheKiB - 128) * 1024);
    }
    options.pageCacheKiB = std::max<std::size_t>(1, options.pageCacheKiB / count);
    if (options.writerLimit && options.writerLimit < static_cast<unsigned>(count))
        impl_->gate = std::make_shared<WriterGate>(options.writerLimit);
    options.shards = 1;
    options.regions = {};
    // A shard created to complete an interrupted layout takes the root's
    // schema, so the release that created the root can still open it.
    const auto version = scalar(db, "PRAGMA user_version");
    for (int i = 0; i < count; ++i) {
        auto path = database;
        path += ".part-" + std::to_string(i) + ".sqlite";
        shards_.push_back(std::unique_ptr<FeatureStore>(new FeatureStore(path, mode, options, version)));
        shards_.back()->impl_->gate = impl_->gate;
    }
}

// The directory has one immutable row per chart name, independent of edition,
// archive, worker count and the architecture reopening the cache.
FeatureStore& FeatureStore::route(std::string_view source, std::string_view member, bool writing) const {
    auto key = member.empty() ? source : member;
    key.remove_prefix(key.find_last_of("/\\") + 1);
    key = key.substr(0, key.find_last_of('.'));
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    Xxh64 hash;
    hash.add(key.data(), key.size());
    const auto fallback = hash.value() % shards_.size();
    const auto find = [&]() -> std::optional<std::size_t> {
        const Statement row(db, "SELECT shard FROM feature_route WHERE cell=?1", &impl_->statements);
        row.bind(1, key);
        if (row.row()) return row.integer(0);
        return {};
    };
    if (const auto id = find()) return *shards_.at(*id);
    if (!writing) return *shards_[fallback];
    // Pin cells with no catalogue geometry before staging, even when another
    // process is adding a regional plan concurrently.
    const Statement insert(db, "INSERT OR IGNORE INTO feature_route VALUES(?1,?2,1)");
    insert.bind(1, key);
    insert.bind(2, static_cast<sqlite3_int64>(fallback));
    insert.run();
    return *shards_.at(find().value());
}

} // namespace chart
