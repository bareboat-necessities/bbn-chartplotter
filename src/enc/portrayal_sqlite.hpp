/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "cache/cache_file.hpp"

#include <sqlite3.h>

#include <concepts>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>

namespace chart::portrayal_sqlite {

[[noreturn]] inline void fail(sqlite3* db) {
    throw std::runtime_error(std::string("ENC portrayal spool: ") + sqlite3_errmsg(db));
}

inline void execute(sqlite3* db, const char* sql) {
    if (sqlite3_exec(db, sql, nullptr, nullptr, nullptr) != SQLITE_OK) fail(db);
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) {
        if (sqlite3_prepare_v2(db, sql, -1, &statement_, nullptr) != SQLITE_OK) fail(db);
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    void reset() {
        sqlite3_reset(statement_);
        sqlite3_clear_bindings(statement_);
    }

    template<class... Args>
    void bind(const Args&... args) {
        reset();
        int index = 0;
        (bindValue(++index, args), ...);
    }

    template<class... Args>
    void run(const Args&... args) {
        bind(args...);
        if (next()) throw std::runtime_error("Unexpected row in S-57 portrayal spool");
    }

    bool next() {
        const auto code = sqlite3_step(statement_);
        if (code != SQLITE_DONE && code != SQLITE_ROW) fail(database());
        return code == SQLITE_ROW;
    }

    [[nodiscard]] double real(int column) const { return sqlite3_column_double(statement_, column); }
    [[nodiscard]] sqlite3_int64 integer(int column) const { return sqlite3_column_int64(statement_, column); }
    [[nodiscard]] bool isNull(int column) const { return sqlite3_column_type(statement_, column) == SQLITE_NULL; }
    [[nodiscard]] std::string text(int column) const {
        const auto* value = reinterpret_cast<const char*>(sqlite3_column_text(statement_, column));
        return value ? std::string(value, static_cast<std::size_t>(sqlite3_column_bytes(statement_, column)))
                     : std::string{};
    }
    [[nodiscard]] std::span<const std::uint8_t> blob(int column) const {
        return {static_cast<const std::uint8_t*>(sqlite3_column_blob(statement_, column)),
                static_cast<std::size_t>(sqlite3_column_bytes(statement_, column))};
    }

private:
    [[nodiscard]] sqlite3* database() const { return sqlite3_db_handle(statement_); }
    void check(int code) const { if (code != SQLITE_OK) fail(database()); }

    template<std::integral T>
    void bindValue(int column, T value) {
        check(sqlite3_bind_int64(statement_, column, static_cast<sqlite3_int64>(value)));
    }
    void bindValue(int column, double value) {
        check(sqlite3_bind_double(statement_, column, value));
    }
    void bindValue(int column, std::optional<double> value) {
        if (value) bindValue(column, *value);
        else check(sqlite3_bind_null(statement_, column));
    }
    void bindValue(int column, std::string_view value) {
        check(sqlite3_bind_text64(statement_, column, value.data(), value.size(), SQLITE_TRANSIENT, SQLITE_UTF8));
    }
    void bindValue(int column, std::span<const std::uint8_t> value) {
        check(sqlite3_bind_blob64(statement_, column, value.data(), value.size(), SQLITE_TRANSIENT));
    }
    sqlite3_stmt* statement_{};
};

class Database {
public:
    Database(const std::filesystem::path& name, std::stop_token stop, const char* schema)
        : stop_(stop), file_(name), database_(open(file_.path()), sqlite3_close) {
        sqlite3_progress_handler(database_.get(), 1000, [](void* context) -> int {
            return static_cast<const std::stop_token*>(context)->stop_requested();
        }, &stop_);
        execute(database_.get(), "PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; PRAGMA cache_size=-512;"
                                 "PRAGMA cache_spill=ON; PRAGMA temp_store=FILE; PRAGMA mmap_size=0;");
        execute(database_.get(), schema);
    }

    [[nodiscard]] sqlite3* get() const { return database_.get(); }

private:
    static sqlite3* open(const std::filesystem::path& path) {
        sqlite3* raw{};
        const auto result = sqlite3_open_v2(path.c_str(), &raw, SQLITE_OPEN_READWRITE | SQLITE_OPEN_PRIVATECACHE, nullptr);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        if (result != SQLITE_OK) fail(raw);
        return db.release();
    }

    std::stop_token stop_;
    StagedFile file_;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_;
};

} // namespace chart::portrayal_sqlite
