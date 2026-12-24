/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/transactions.hpp"
#include "cache/preparation_profile.hpp"
#include "charts/pack_roots.hpp"
#include "cache/cache_paths.hpp"
#include "platform/files.hpp"
#include <cerrno>
#include <system_error>
#include <thread>

#include <fcntl.h>
#ifndef _WIN32
#include <unistd.h>
#endif

namespace chart::feature_store_detail {

ActiveRead::ActiveRead(sqlite3* db, bool attached, std::stop_token stop) : db_(db) {
    if (stop.stop_requested()) {
        db_ = nullptr;
        return;
    }
    if (!attached) {
        execute(db_, "BEGIN");
        try {
            const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
            static_cast<void>(data.row());
        } catch (...) {
            close();
            throw;
        }
        return;
    }
    auto lock = pathFromPortableText(sqlite3_db_filename(db_, "generation_inventory"));
    // Pack inventories never change. Their lease belongs beside the
    // revision, keeping the installed files byte-for-byte untouched.
    if (std::ranges::count(vectorPackRoots(), lock.parent_path())) {
        lock = lock.parent_path();
        lock += ".lease";
    } else {
        lock += ".read.lock";
    }
    const auto lease = chart::platform::open(lock, O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lease < 0) throw std::system_error(errno, std::generic_category(), "Open inventory snapshot lock");
    try {
        const int mode = LOCK_SH | (stop.stop_possible() ? LOCK_NB : 0);
        while (chart::platform::flock(lease, mode) != 0) {
            const int failure = errno;
            if (stop.stop_requested()) {
                chart::platform::close(lease);
                db_ = nullptr;
                return;
            }
            if (failure == EINTR) continue;
            if (stop.stop_possible() && failure == EWOULDBLOCK) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }
            throw std::system_error(failure, std::generic_category(), "Lock inventory snapshot");
        }
        execute(db_, "BEGIN");
        const Statement head(db_, "SELECT active FROM generation_inventory.head LIMIT 1");
        static_cast<void>(head.row());
        const Statement data(db_, "SELECT id FROM main.dataset LIMIT 1");
        static_cast<void>(data.row());
    } catch (...) {
        chart::platform::close(lease);
        close();
        throw;
    }
    chart::platform::close(lease);
}

} // namespace chart::feature_store_detail

namespace chart {

using namespace feature_store_detail;

// Requires mutex. Earlier cells already reported success, so a failed
// shared commit is also kept for commitDeferred().
void FeatureStore::Impl::commitShared() {
    if (!shared) return;
    shared = false;
    try {
        if (sqlite3_get_autocommit(database.get()))
            throw std::runtime_error("Shared chart feature transaction rolled back");
        execute(database.get(), "COMMIT");
    } catch (...) {
        sqlite3_exec(database.get(), "ROLLBACK", nullptr, nullptr, nullptr);
        if (!sharedFailure) sharedFailure = std::current_exception();
        throw;
    }
}

#ifdef __linux__
static void syncWalFile(const std::filesystem::path& file) {
    const auto fd = platform::open(file, O_RDONLY | O_CLOEXEC);
    // SQLite removes a WAL only after syncing its pages to the database.
    if (fd < 0 && errno == ENOENT) return;
    if (fd < 0) throw std::system_error(errno, std::generic_category(), "Open chart feature WAL");
    int error{};
    while (platform::fsync(fd) != 0) {
        if (errno == EINTR) continue;
        error = errno;
        break;
    }
    platform::close(fd);
    if (error) throw std::system_error(error, std::generic_category(), "Sync chart feature WAL");
}
#endif

// Requires mutex. The connection has the WAL open for any frame it wrote or read.
void FeatureStore::Impl::syncWal() {
    sqlite3_file* wal{};
    if (sqlite3_file_control(database.get(), "main", SQLITE_FCNTL_JOURNAL_POINTER, &wal) == SQLITE_OK && wal &&
        wal->pMethods) {
        prep::Timer timer(prep::fileSync);
        sqlite::check(database.get(), wal->pMethods->xSync(wal, SQLITE_SYNC_NORMAL), "Sync chart feature WAL");
    }
    unsynced = false;
}

void FeatureStore::Impl::settle() noexcept {
    const std::lock_guard lock(mutex);
    try {
        commitShared();
    } catch (...) {
    }
}

// Keep the feature snapshot that established that there was no binding.
// Otherwise a writer could bind and stage rows between this check and
// the lookup through the standalone view.
ActiveRead FeatureStore::Impl::beginVisibleRead(std::stop_token stop) {
    auto* db = database.get();
    ActiveRead read(db, attached, stop);
    if (attached || stop.stop_requested()) return read;
    if (!loadBinding()) return read;
    read.close();
    attachInventory();
    return ActiveRead(db, true, stop);
}

bool FeatureStore::beginInitialImport() {
    if (!shards_.empty()) {
        try {
            for (auto& shard : shards_) {
                if (shard->beginInitialImport()) continue;
                endInitialImport();
                return false;
            }
            return true;
        } catch (...) {
            endInitialImport();
            throw;
        }
    }
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    if (!impl_->attached || impl_->initialImport || scalar(db, "SELECT EXISTS(SELECT 1 FROM dataset)")) return false;
    // The first load mostly appends pages. A rollback journal only needs
    // preimages of existing pages, while WAL would write every new page twice.
    const Statement mode(db, "PRAGMA main.journal_mode=DELETE");
    impl_->initialImport = mode.row() && mode.text(0) == "delete";
    return impl_->initialImport;
}

void FeatureStore::endInitialImport() {
    for (auto& shard : shards_) shard->endInitialImport();
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->initialImport) return;
    execute(impl_->database.get(), "PRAGMA main.journal_mode=WAL");
    impl_->initialImport = false;
}

void FeatureStore::commitDeferred() {
    for (auto& shard : shards_) shard->commitDeferred();
    const std::lock_guard lock(impl_->mutex);
    impl_->commitShared();
    if (auto failure = std::exchange(impl_->sharedFailure, nullptr)) std::rethrow_exception(failure);
}

void FeatureStore::deferCommitSync(bool deferred) {
    deferCommitSync(deferred, shards_.empty() ? 1 : static_cast<int>(shards_.size()));
}

void FeatureStore::deferCommitSync(bool deferred, int writers) {
    for (auto& shard : shards_) shard->deferCommitSync(deferred, writers);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    if (!deferred) {
        impl_->commitShared();
        impl_->sharedFailure = nullptr;
    }
    if (deferred != impl_->deferred) {
        // Cells rewrite the same index pages. Allow 256 MiB of WAL in total
        // between checkpoints, so each one copies fewer stale versions.
        if (deferred) impl_->autocheckpoint = scalar(db, "PRAGMA wal_autocheckpoint");
        const auto pages = deferred ? std::max<sqlite3_int64>(impl_->autocheckpoint, 65536 / writers)
                                    : impl_->autocheckpoint;
        execute(db, ("PRAGMA wal_autocheckpoint = " + std::to_string(pages)).c_str());
    }
    impl_->deferred = deferred;
    execute(db, deferred ? "PRAGMA main.synchronous = NORMAL" : "PRAGMA main.synchronous = FULL");
    if (!deferred) impl_->syncWal();
}

void FeatureStore::relaxCommitSync(bool relaxed) {
    for (auto& shard : shards_) shard->relaxCommitSync(relaxed);
    const std::lock_guard lock(impl_->mutex);
    if (impl_->relaxed == (relaxed ? 0 : 1)) {
        auto* db = impl_->database.get();
        execute(db, relaxed ? "PRAGMA main.synchronous = NORMAL" : "PRAGMA main.synchronous = FULL");
        if (const auto pages = impl_->checkpointPages)
            execute(db, ("PRAGMA wal_autocheckpoint = " + std::to_string(relaxed ? 4 * pages : pages)).c_str());
    }
    if (relaxed) ++impl_->relaxed;
    else --impl_->relaxed;
}

void FeatureStore::checkpoint() {
    for (auto& shard : shards_) shard->checkpoint();
    std::string file;
    {
        const std::lock_guard lock(impl_->mutex);
        auto* db = impl_->database.get();
        int written{}, unused{};
        if (!impl_->checkpointPages ||
            sqlite3_db_status(db, SQLITE_DBSTATUS_CACHE_WRITE, &written, &unused, 0) != SQLITE_OK ||
            written - impl_->checkpointed < static_cast<int>(impl_->checkpointPages)) return;
        impl_->checkpointed = written;
        file = sqlite3_db_filename(db, "main");
    }
    // Like an automatic checkpoint, this can fail without harm. The next one
    // copies the same pages.
    const auto side = sqlite::open(file.c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_NOMUTEX, "Open chart feature database " + file);
    (void)scalar(side.get(), "PRAGMA schema_version"); // Opens the WAL.
    (void)sqlite3_wal_checkpoint_v2(side.get(), "main", SQLITE_CHECKPOINT_PASSIVE, nullptr, nullptr);
}

void FeatureStore::syncCommits() {
    for (auto& shard : shards_) shard->syncCommits();
    const std::lock_guard syncing(impl_->syncing);
    std::unique_lock lock(impl_->mutex);
    if (!impl_->unsynced) return;
#ifdef __linux__
    // Use another descriptor, so other cells can write rows during the flush.
    // SQLite has no locks on the WAL file that closing it would release. A
    // commit after this point sets the flag again.
    const auto file = std::filesystem::path(sqlite3_filename_wal(sqlite3_db_filename(impl_->database.get(), "main")));
    impl_->unsynced = false;
    lock.unlock();
    try {
        prep::Timer timer(prep::fileSync);
        syncWalFile(file);
    } catch (...) {
        lock.lock();
        impl_->unsynced = true;
        throw;
    }
#else
    impl_->syncWal();
#endif
}

void FeatureStore::retainVersion(const DatasetVersionRef& version) {
    // The route may be as recent as the rows.
    if (!shards_.empty()) route(version.source, version.member).retainVersion(version);
    const std::lock_guard lock(impl_->mutex);
    impl_->unsynced = true;
}

void FeatureStore::stageGroup(const std::function<void(const GroupWriter&)>& prepare, std::stop_token stop) {
    if (!shards_.empty()) {
        // Open all transactions before posting any work. Join the workers
        // before the first commit. Inventory publication follows every commit.
        std::atomic<bool> failed{};
        const auto open = [&](auto& self, std::size_t index) -> void {
            if (index < shards_.size()) {
                shards_[index]->stageGroup([&](const GroupWriter&) { self(self, index + 1); }, stop);
                return;
            }
            prepare([&](const DatasetVersionRef& version, const ChartRecordSource& records,
                        std::stop_token token, const WhileQueued& work) {
                try {
                    if (write(version, records, true, token, true, work) != StageResult::written)
                        throw std::runtime_error("Chart already staged during initial import");
                } catch (...) {
                    failed = true;
                    throw;
                }
            });
            if (failed) throw std::runtime_error("Incomplete chart feature group");
        };
        return open(open, 0);
    }
    checkStop(stop);
    std::unique_lock lock(impl_->mutex);
    if (!impl_->initialImport) throw std::logic_error("Grouped staging requires a fresh feature index");
    auto* db = impl_->database.get();
    Transaction transaction(db, false);
    // Do not take a write lock on the attached inventory.
    execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
    std::atomic<bool> failed{};
    lock.unlock();
    try {
        prepare([&](const DatasetVersionRef& version, const ChartRecordSource& records,
                    std::stop_token token, const WhileQueued& work) {
            try {
                if (write(version, records, true, token, true, work) != StageResult::written) {
                    throw std::runtime_error("Chart already staged during initial import");
                }
            } catch (...) {
                failed = true;
                throw;
            }
        });
    } catch (...) {
        lock.lock();
        throw;
    }
    lock.lock();
    checkStop(stop);
    if (failed) throw std::runtime_error("Incomplete chart feature group");
    const auto start = std::chrono::steady_clock::now();
    prep::Timer commitTimer(prep::commit);
    transaction.commit();
    if (impl_->profile) impl_->commitNs += std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now() - start).count();
}

} // namespace chart
