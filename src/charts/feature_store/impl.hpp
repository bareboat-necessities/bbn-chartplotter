/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/forms.hpp"
#include "charts/feature_store/schema.hpp"
#include <atomic>
#include <chrono>
#include <mutex>
#include <semaphore>
#include <utility>

namespace chart::feature_store_detail {

class FeatureWriter;
using WriterGate = std::counting_semaphore<8>;

// Take the inventory snapshot first. Every generation referenced by that
// snapshot was durably staged before the head changed, so the later feature
// snapshot can always see its rows.
class ActiveRead {
public:
    ActiveRead(sqlite3* db, bool attached, std::stop_token stop = {});
    ActiveRead(ActiveRead&& other) noexcept : db_(std::exchange(other.db_, nullptr)) {}
    ActiveRead& operator=(ActiveRead&&) = delete;
    ~ActiveRead() { close(); }

    void close() noexcept {
        if (auto* db = std::exchange(db_, nullptr)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
    }

private:
    sqlite3* db_;
};

} // namespace chart::feature_store_detail

namespace chart {

struct FeatureStore::Impl {
    std::shared_ptr<feature_store_detail::WriterGate> gate;
    const std::uint64_t connectionId = [] {
        static std::atomic<std::uint64_t> next{};
        return ++next;
    }();
    std::shared_ptr<ResourceManager> resources;
    std::size_t pageCacheKiB;
    ResourceReservation pageCache, inventoryCache;
    sqlite::Connection database{nullptr, sqlite3_close};
    mutable feature_store_detail::ReadStatements statements;
    // After `database`, so its statement is finalized first.
    mutable feature_store_detail::StoredForms forms{resources.get(), &pageCache};
    mutable std::mutex mutex;
    std::filesystem::path inventoryPath;
    bool attached{};
    bool initialImport{};
    feature_store_detail::StoreForms admitted;
    // While deferred, commits skip the WAL sync and cells queued on the writer
    // can share one transaction. Each cell writes inside its own savepoint.
    bool deferred{}, shared{};
    // While relaxed, commits skip the WAL sync but never share a transaction.
    unsigned relaxed{};
    bool unsynced{};
    // Taken before mutex, and held until the WAL is durable. A second caller
    // must not return while the flush that covers its rows is still running.
    std::mutex syncing;
    // Pages this connection wrote before the last checkpoint().
    unsigned checkpointPages{};
    int checkpointed{};
    sqlite3_int64 autocheckpoint{};
    std::chrono::steady_clock::time_point sharedSince;
    std::exception_ptr sharedFailure;
    std::unique_ptr<feature_store_detail::FeatureWriter> writer;
    bool profile{};
    std::atomic_uint64_t encoded{}, streamed{}, encodeNs{}, queueNs{}, writeNs{}, spatialNs{}, textNs{}, commitNs{};

    Impl(const std::filesystem::path& path, Mode mode, const Options& options, bool exactVersionsOnly = false,
         sqlite3_int64 created = feature_store_detail::schemaVersion);
    ~Impl();

    void commitShared();
    void syncWal();
    void settle() noexcept;
    void reserveInventoryCache();
    bool loadBinding();
    void attachInventory();
    Revision revision() const;
    feature_store_detail::ActiveRead beginVisibleRead(std::stop_token stop = {});
};

} // namespace chart
