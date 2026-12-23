// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <concepts>
#include <cstdint>
#include <memory>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace sqlite {

using Connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Prepared = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
using Bytes = std::span<const std::uint8_t>;

struct Error : std::runtime_error {
    Error(sqlite3* db, int result, std::string_view operation)
        : std::runtime_error(std::string(operation) + ": " + (db ? sqlite3_errmsg(db) : sqlite3_errstr(result))),
          code(result), extended(db ? sqlite3_extended_errcode(db) : result) {}
    int code, extended;
};

inline void check(sqlite3* db, int result, std::string_view operation) {
    if (result != SQLITE_OK) throw Error(db, result, operation);
}

inline Connection open(const char* filename, int flags, std::string_view operation = "Open SQLite database",
                       const char* vfs = nullptr) {
    sqlite3* raw{};
    const int status = sqlite3_open_v2(filename, &raw, flags, vfs);
    Connection owner(raw, sqlite3_close);
    check(raw, status, operation);
    return owner;
}

inline void execute(sqlite3* db, const char* sql) {
    check(db, sqlite3_exec(db, sql, nullptr, nullptr, nullptr), "Execute SQL");
}

inline Prepared prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* raw{};
    const auto status = sqlite3_prepare_v2(db, sql, -1, &raw, nullptr);
    Prepared owner(raw, sqlite3_finalize);
    check(db, status, "Prepare SQL");
    if (!raw) throw std::invalid_argument("Empty SQL statement");
    return owner;
}

// The caller serializes access and destroys all statements before the connection.
// Pool storage is optional. A leased statement is absent until reset and cleared.
class Pool {
public:
    explicit Pool(std::size_t budget) : limit_(budget) {}
    Pool(const Pool&) = delete;
    ~Pool() {
        while (count_) sqlite3_finalize(entries_[--count_].statement);
    }
    sqlite3_stmt* take(sqlite3* db, std::string_view sql) {
        if (db_ && db_ != db) throw std::logic_error("Statement pool belongs to a different connection");
        db_ = db;
        for (std::size_t i = 0; i < count_; ++i)
            if (sql == sqlite3_sql(entries_[i].statement)) return remove(i);
        return nullptr;
    }
    void release(sqlite3_stmt* item) noexcept {
        const auto bytes = static_cast<std::size_t>(sqlite3_stmt_status(item, SQLITE_STMTSTATUS_MEMUSED, 0));
        if (sqlite3_reset(item) != SQLITE_OK || sqlite3_clear_bindings(item) != SQLITE_OK || bytes > limit_) {
            sqlite3_finalize(item);
            return;
        }
        while (count_ == entries_.size() || bytes > limit_ - used_) sqlite3_finalize(remove(0));
        entries_[count_++] = {item, bytes};
        used_ += bytes;
    }
private:
    sqlite3_stmt* remove(std::size_t index) {
        const auto item = entries_[index];
        used_ -= item.bytes;
        std::move(entries_.begin() + index + 1, entries_.begin() + count_, entries_.begin() + index);
        --count_;
        return item.statement;
    }
    struct Entry { sqlite3_stmt* statement; std::size_t bytes; };
    std::array<Entry, 10> entries_{};
    std::size_t count_{}, used_{}, limit_;
    sqlite3* db_{};
};

class Statement {
public:
    Statement(sqlite3* db, const char* sql, Pool* pool = nullptr) : pool_(pool) {
        if (pool_ && (statement_ = pool_->take(db, sql))) return;
        statement_ = prepare(db, sql).release();
    }
    Statement(sqlite3* db, const std::string& sql, Pool* pool = nullptr) : Statement(db, sql.c_str(), pool) {}
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    ~Statement() {
        if (pool_) pool_->release(statement_);
        else sqlite3_finalize(statement_);
    }
    sqlite3_stmt* get() const { return statement_; }
    void bindNull(int i) const { verify(sqlite3_bind_null(get(), i)); }
    void bind(int i, std::string_view v) const {
        verify(sqlite3_bind_text64(get(), i, v.empty() ? "" : v.data(), v.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bind(int i, Bytes v) const {
        verify(v.empty() ? sqlite3_bind_zeroblob(get(), i, 0) :
               sqlite3_bind_blob64(get(), i, v.data(), v.size(), SQLITE_TRANSIENT));
    }
    template<std::integral T> void bind(int i, T v) const {
        verify(sqlite3_bind_int64(get(), i, static_cast<sqlite3_int64>(v)));
    }
    void bind(int i, double v) const { verify(sqlite3_bind_double(get(), i, v)); }
    void reset() const {
        const int status = sqlite3_reset(get());
        const int cleared = sqlite3_clear_bindings(get());
        verify(status);
        verify(cleared);
    }
    bool row() const {
        const int status = sqlite3_step(get());
        if (status == SQLITE_ROW) return true;
        if (status == SQLITE_DONE) return false;
        throw Error(sqlite3_db_handle(get()), status, "Step SQL");
    }
    void run() const {
        if (row()) throw std::runtime_error("Unexpected SQL result row");
        reset();
    }
    int type(int i) const { return sqlite3_column_type(get(), i); }
    bool null(int i) const { return type(i) == SQLITE_NULL; }
    sqlite3_int64 integer(int i) const { return sqlite3_column_int64(get(), i); }
    double real(int i) const { return sqlite3_column_double(get(), i); }
    // Borrowed text and bytes expire on conversion of the same column, step,
    // reset or destruction. Call null() first when NULL differs from empty.
    std::string_view textView(int i) const {
        auto* p = reinterpret_cast<const char*>(sqlite3_column_text(get(), i));
        return p ? std::string_view(p, sqlite3_column_bytes(get(), i)) : std::string_view{};
    }
    Bytes bytes(int i) const {
        auto* p = static_cast<const std::uint8_t*>(sqlite3_column_blob(get(), i));
        return p ? Bytes(p, sqlite3_column_bytes(get(), i)) : Bytes{};
    }
    std::string text(int i) const { return std::string(textView(i)); }
    std::vector<std::uint8_t> blob(int i) const {
        const auto v = bytes(i);
        return {v.begin(), v.end()};
    }
private:
    void verify(int status) const {
        if (status != SQLITE_OK) throw Error(sqlite3_db_handle(get()), status, "Bind or reset SQL");
    }
    Pool* pool_;
    sqlite3_stmt* statement_{};
};

class Transaction {
public:
    explicit Transaction(sqlite3* db, bool immediate = true) : db_(db) {
        execute(db_, immediate ? "BEGIN IMMEDIATE" : "BEGIN");
    }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    ~Transaction() {
        if (db_ && !sqlite3_get_autocommit(db_)) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
    }
    void commit() {
        execute(db_, "COMMIT");
        db_ = nullptr;
    }
private:
    sqlite3* db_;
};

// Exclusive use of the connection's progress callback for this scope.
class Progress {
public:
    Progress(sqlite3* db, int interval, std::stop_token stop) : db_(db), stop_(stop) {
        sqlite3_progress_handler(db, interval, [](void* token) -> int {
            return static_cast<std::stop_token*>(token)->stop_requested();
        }, &stop_);
    }
    Progress(const Progress&) = delete;
    Progress& operator=(const Progress&) = delete;
    ~Progress() { sqlite3_progress_handler(db_, 0, nullptr, nullptr); }
private:
    sqlite3* db_;
    std::stop_token stop_;
};

} // namespace sqlite
