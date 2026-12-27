// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once
#include "sqlite/sqlite.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace chart::hydro {
// Reference stations can have valid regular samples without extrema.
inline void clearForecastEvents(sqlite3* db, std::int64_t station) {
    sqlite::Statement events(db,"DELETE FROM supplemental WHERE station=? AND kind=3");
    events.bind(1,station);
    events.run();
}

// A station can retain its regular samples even if NOAA denies extrema.
// Commit the complete set only after both station passes finish. Neither
// network requests nor per-station availability transactions run inside it.
using EventDenials = std::vector<std::pair<std::int64_t,std::string>>;
inline void replaceEventDenials(sqlite3* db, const EventDenials& denials) {
    sqlite::Transaction tx(db);
    sqlite::execute(db,"CREATE TABLE IF NOT EXISTS reference_event_denials("
                       "station INTEGER PRIMARY KEY,reason TEXT NOT NULL);"
                       "DELETE FROM reference_event_denials");
    sqlite::Statement record(db,"INSERT INTO reference_event_denials(station,reason) VALUES(?,?)");
    for (const auto& [station,reason] : denials) {
        clearForecastEvents(db,station);
        record.bind(1,station);
        record.bind(2,reason);
        record.run();
        record.reset();
    }
    tx.commit();
}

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
    clearForecastEvents(db,station);
    sqlite::Statement mark(db,"INSERT OR REPLACE INTO unavailable VALUES(?,?)");
    mark.bind(1,station);
    mark.bind(2,reason);
    mark.run();
    tx.commit();
}
}
