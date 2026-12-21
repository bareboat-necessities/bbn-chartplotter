/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/statement.hpp"
#include <chrono>

namespace chart::feature_store_detail {

// One cell inside a deferred shared transaction. Failures roll back only
// this cell unless SQLite already abandoned the whole transaction. Only cells
// on the writer thread leave it open, for the next queued cell or the linger.
template <class Impl>
class SharedCell {
    Impl& impl_;
    bool queued_, done_{};

    [[nodiscard]] bool keep() const {
        // Other writers wait for about a second at most, within their busy timeout.
        return queued_ && std::chrono::steady_clock::now() - impl_.sharedSince < std::chrono::seconds(1);
    }
public:
    SharedCell(Impl& impl, bool queued) : impl_(impl), queued_(queued) {
        auto* db = impl_.database.get();
        if (impl_.shared && sqlite3_get_autocommit(db)) {
            // An earlier error made SQLite abandon the shared transaction.
            impl_.shared = false;
            if (!impl_.sharedFailure)
                impl_.sharedFailure = std::make_exception_ptr(std::runtime_error("Shared chart feature transaction rolled back"));
        }
        if (!impl_.shared) {
            execute(db, "BEGIN");
            try {
                // Take the main write lock without locking the attached inventory.
                execute(db, "UPDATE main.dataset SET managed=managed WHERE 0");
            } catch (...) {
                sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
                throw;
            }
            impl_.shared = true;
            impl_.sharedSince = std::chrono::steady_clock::now();
        }
        execute(db, "SAVEPOINT cell");
    }
    SharedCell(const SharedCell&) = delete;
    SharedCell& operator=(const SharedCell&) = delete;
    void release() {
        execute(impl_.database.get(), "RELEASE cell");
        done_ = true;
        if (!keep()) impl_.commitShared();
    }
    ~SharedCell() {
        if (done_) return;
        auto* db = impl_.database.get();
        if (!sqlite3_get_autocommit(db) &&
            sqlite3_exec(db, "ROLLBACK TO cell; RELEASE cell", nullptr, nullptr, nullptr) == SQLITE_OK) {
            if (keep()) return;
            try {
                impl_.commitShared();
            } catch (...) {
            }
            return;
        }
        if (!sqlite3_get_autocommit(db)) sqlite3_exec(db, "ROLLBACK", nullptr, nullptr, nullptr);
        impl_.shared = false;
        if (!impl_.sharedFailure)
            impl_.sharedFailure = std::make_exception_ptr(std::runtime_error("Shared chart feature transaction rolled back"));
    }
};

} // namespace chart::feature_store_detail
