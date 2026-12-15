#pragma once

#include "charts/feature_store.hpp"
#include <sqlite3.h>
#include <memory>
#include <stdexcept>

namespace chart {
inline std::vector<DatasetVersionRef> versions(const char* path) {
    sqlite3* raw{};
    const auto opened = sqlite3_open_v2(path, &raw, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
    if (opened != SQLITE_OK) throw std::runtime_error("cannot open feature store");
    sqlite3_stmt* statement{};
    if (sqlite3_prepare_v2(raw, "SELECT source, member, fingerprint FROM dataset ORDER BY cell", -1,
                           &statement, nullptr) != SQLITE_OK) throw std::runtime_error(sqlite3_errmsg(raw));
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> stmt(statement, sqlite3_finalize);
    const auto text = [&](int i) { return reinterpret_cast<const char*>(sqlite3_column_text(statement, i)); };
    std::vector<DatasetVersionRef> keys;
    int rc;
    while ((rc = sqlite3_step(statement)) == SQLITE_ROW) keys.push_back({text(0), text(1), text(2)});
    if (rc != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(raw));
    return keys;
}
} // namespace chart
