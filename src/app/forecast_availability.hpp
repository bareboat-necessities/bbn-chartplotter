// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once
#include "sqlite/sqlite.hpp"
#include <cstdint>
#include <string_view>

namespace chart::hydro {
// Readers follow products directly. Invalidate the old prediction in the
// same transaction as the denial, without removing the station or shared data.
inline void markUnavailable(sqlite3* db, std::int64_t station, std::string_view reason) {
    sqlite::Transaction tx(db);
    sqlite::Statement unlink(db,"DELETE FROM products WHERE station=? AND kind=0 RETURNING path");
    unlink.bind(1,station);
    if (unlink.row()) {
        const auto path=unlink.text(0);
        unlink.reset();
        sqlite::Statement orphan(db,"DELETE FROM files WHERE path=?1 AND NOT EXISTS "
                                    "(SELECT 1 FROM products WHERE path=?1)");
        orphan.bind(1,path);
        orphan.run();
    }
    sqlite::Statement events(db,"DELETE FROM supplemental WHERE station=? AND kind=3");
    events.bind(1,station);
    events.run();
    sqlite::Statement mark(db,"INSERT OR REPLACE INTO unavailable VALUES(?,?)");
    mark.bind(1,station);
    mark.bind(2,reason);
    mark.run();
    tx.commit();
}
}
