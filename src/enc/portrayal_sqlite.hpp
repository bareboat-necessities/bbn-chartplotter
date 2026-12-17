/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "platform/files.hpp"
#include "cache/cache_file.hpp"

#include "sqlite/sqlite.hpp"

#include <concepts>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>

namespace chart::portrayal_sqlite {

using sqlite::execute;

class Statement : public sqlite::Statement {
public:
    using sqlite::Statement::Statement;
    bool next() const { return row(); }
    bool isNull(int i) const { return null(i); }
    auto blob(int i) const { return bytes(i); }

    template<class... Args>
    void bind(const Args&... args) {
        reset();
        int index = 0;
        (value(++index, args), ...);
    }
    template<class... Args>
    void run(const Args&... args) {
        bind(args...);
        if (next()) throw std::runtime_error("Unexpected row in S-57 portrayal spool");
    }

private:
    template<class T> void value(int i, const T& v) { sqlite::Statement::bind(i, v); }
    void value(int i, std::optional<double> v) {
        if (v) sqlite::Statement::bind(i, *v);
        else bindNull(i);
    }
};

class Database {
public:
    Database(const std::filesystem::path& name, std::stop_token stop, const char* schema)
        : file_(name), database_(sqlite::open(chart::platform::narrow(file_.path()).c_str(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_PRIVATECACHE,
                                              "Open ENC portrayal spool")), progress_(database_.get(), 1000, stop) {
        execute(database_.get(), "PRAGMA journal_mode=OFF; PRAGMA synchronous=OFF; PRAGMA cache_size=-512;"
                                 "PRAGMA cache_spill=ON; PRAGMA temp_store=FILE; PRAGMA mmap_size=0;");
        execute(database_.get(), schema);
    }

    [[nodiscard]] sqlite3* get() const { return database_.get(); }

private:
    StagedFile file_;
    sqlite::Connection database_;
    sqlite::Progress progress_;
};

} // namespace chart::portrayal_sqlite
