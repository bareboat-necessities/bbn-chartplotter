// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "compact_geometry.hpp"
#include "sqlite/sqlite.hpp"
#include <string_view>

namespace chart_api::chart::routing::compact {
inline constexpr int schema = 5;

inline void initialize(sqlite3 *db) {
    sqlite::execute(db, "PRAGMA trusted_schema=OFF; PRAGMA foreign_keys=ON");
    sqlite::Transaction tx(db);
    sqlite::Statement version(db, "PRAGMA user_version");
    if (!version.row()) throw std::runtime_error("Cannot read routing version");
    auto v = version.integer(0);
    version.reset();
    if (!v) {
        sqlite::Statement tables(db, "SELECT 1 FROM sqlite_schema WHERE type='table' LIMIT 1");
        if (tables.row()) throw std::runtime_error("Remove the obsolete writable routing.sqlite and rebuild the index");
        sqlite::execute(db, R"(
            CREATE TABLE sources(id INTEGER PRIMARY KEY, fingerprint TEXT NOT NULL UNIQUE);
            CREATE TABLE geometry(
                source INTEGER NOT NULL REFERENCES sources(id) ON DELETE CASCADE,
                hash INTEGER NOT NULL, outline BLOB, mesh BLOB, triangles INTEGER NOT NULL,
                checksum INTEGER NOT NULL, PRIMARY KEY(source,hash),
                CHECK(outline IS NOT NULL OR mesh IS NOT NULL),
                CHECK((mesh IS NULL AND triangles=0) OR (mesh IS NOT NULL AND triangles BETWEEN 1 AND 349525))
            ) WITHOUT ROWID;
            PRAGMA user_version=5;
        )");
    } else if (v != schema) {
        throw std::runtime_error("Unsupported routing index");
    }
    tx.commit();
}

inline bool current(sqlite3 *db) {
    sqlite::Statement version(db, "PRAGMA user_version");
    return version.row() && version.integer(0) == schema;
}

inline std::int64_t checksum(std::string_view fingerprint, std::int64_t hash, View outline,
                             View mesh, std::int64_t count) {
    ::chart::Xxh64 h;
    const std::uint64_t lengths[]{fingerprint.size(), outline.size(), mesh.size()};
    h.add(lengths, sizeof lengths);
    h.add(fingerprint.data(), fingerprint.size());
    h.add(&hash, sizeof hash);
    h.add(&count, sizeof count);
    if (!outline.empty()) h.add(outline.data(), outline.size());
    if (!mesh.empty()) h.add(mesh.data(), mesh.size());
    return std::bit_cast<std::int64_t>(h.value());
}

struct Record {
    Buffer outline, mesh;
    std::int64_t count{};
};

inline bool valid(const sqlite::Statement &s, std::string_view fingerprint, std::int64_t hash) {
    const auto shape = s.bytes(0), mesh = s.bytes(1);
    const auto count = s.integer(2);
    const auto tag = [](View v, Codec kind) {
        return v.size() > 9 && (v.front() == std::uint8_t(Codec::raw) || v.front() == std::uint8_t(kind));
    };
    return !fingerprint.empty() && (!shape.empty() || !mesh.empty()) &&
        (s.null(0) || (s.type(0) == SQLITE_BLOB && tag(shape, Codec::vertices))) &&
        ((s.null(1) && count == 0) ||
         (s.type(1) == SQLITE_BLOB && count > 0 && count <= std::int64_t(maxMesh/24) &&
          tag(mesh, Codec::triangles) && mesh.size() <= maxMesh+9)) &&
        s.type(2) == SQLITE_INTEGER && s.type(3) == SQLITE_INTEGER &&
        checksum(fingerprint, hash, shape, mesh, count) == s.integer(3);
}

class Reader {
    sqlite::Statement find;
public:
    explicit Reader(sqlite3 *db)
        : find(db, "SELECT outline,mesh,triangles,checksum FROM geometry "
                   "WHERE source=(SELECT id FROM sources WHERE fingerprint=?) AND hash=?") {
        if (!current(db)) throw std::runtime_error("Unsupported routing index");
    }
    bool read(std::string_view fingerprint, std::int64_t hash, View original, bool water, Record &out) {
        out = {};
        find.bind(1, fingerprint);
        find.bind(2, hash);
        bool ok = find.row() && valid(find, fingerprint, hash);
        if (ok && !find.null(0)) {
            auto decoded = restoreOutline(original, find.bytes(0));
            if (decoded) out.outline = std::move(*decoded);
            else ok = false;
        }
        if (ok && water) {
            auto decoded = restoreMesh(original, find.bytes(1), find.integer(2));
            if (decoded) {
                out.mesh = std::move(*decoded);
                out.count = find.integer(2);
            } else ok = false;
        }
        find.reset();
        if (!ok) out = {};
        return ok && (!out.outline.empty() || !out.mesh.empty());
    }
};

class Writer {
    sqlite::Statement add, lookup, insert;
    std::string last;
    std::int64_t id{};
public:
    explicit Writer(sqlite3 *db)
        : add(db, "INSERT OR IGNORE INTO sources(fingerprint) VALUES(?)"),
          lookup(db, "SELECT id FROM sources WHERE fingerprint=?"),
          insert(db, "INSERT INTO geometry VALUES(?,?,?,?,?,?) ON CONFLICT(source,hash) DO UPDATE SET "
                     "outline=excluded.outline,mesh=excluded.mesh,triangles=excluded.triangles,checksum=excluded.checksum") {}
    void save(std::string_view fingerprint, std::int64_t hash, const Record &encoded) {
        if (fingerprint.empty()) throw std::invalid_argument("Missing routing fingerprint");
        if (last != fingerprint) {
            add.bind(1, fingerprint);
            add.run();
            lookup.bind(1, fingerprint);
            if (!lookup.row()) throw std::runtime_error("Missing routing source");
            id = lookup.integer(0);
            lookup.reset();
            last = fingerprint;
        }
        insert.bind(1, id);
        insert.bind(2, hash);
        if (encoded.outline.empty()) insert.bindNull(3);
        else insert.bind(3, encoded.outline);
        if (encoded.mesh.empty()) insert.bindNull(4);
        else insert.bind(4, encoded.mesh);
        insert.bind(5, encoded.count);
        insert.bind(6, checksum(fingerprint, hash, encoded.outline, encoded.mesh, encoded.count));
        insert.run();
    }
};

inline std::pair<std::int64_t, std::int64_t> counts(sqlite3 *db, bool verify) {
    if (!current(db)) throw std::runtime_error("Unsupported routing index");
    if (verify) {
        sqlite::Statement integrity(db, "PRAGMA quick_check"), links(db, "PRAGMA foreign_key_check");
        if (!integrity.row() || integrity.textView(0) != "ok" || links.row())
            throw std::runtime_error("Invalid routing database");
        sqlite::Statement rows(db, "SELECT outline,mesh,triangles,checksum,fingerprint,hash FROM geometry "
                                   "JOIN sources ON sources.id=geometry.source");
        std::int64_t outlines = 0, triangles = 0;
        while (rows.row()) {
            if (!valid(rows, rows.textView(4), rows.integer(5)))
                throw std::runtime_error("Invalid compact routing record");
            outlines += !rows.null(0);
            triangles += rows.integer(2);
        }
        return {outlines, triangles};
    }
    sqlite::Statement total(db, "SELECT count(outline),coalesce(sum(triangles),0) FROM geometry");
    if (!total.row()) throw std::runtime_error("Cannot count routing geometry");
    return {total.integer(0), total.integer(1)};
}
} // namespace chart_api::chart::routing::compact
