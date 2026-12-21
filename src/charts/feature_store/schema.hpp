/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/statement.hpp"

namespace chart::feature_store_detail {

// Nullable decoded length marks a losslessly packed geometry.
// Schema 10 may store an OSEA boundary as runs of its owner's rings. Schema 11
// compresses payloads with fixed dictionaries, packs soundings and multipart
// geometry, and may store S-57 feature lines and rings as runs of the cell's
// edges. Schema 9 and 10 stores remain readable and writable in their forms.
inline constexpr int schemaVersion = 11;
inline constexpr int boundarySchemaVersion = 10;

void initialize(sqlite3* db, FeatureStore::Mode mode, const std::filesystem::path& inventory,
                unsigned shards, sqlite3_int64 created);
std::string attachedDatasetViewSql();
void setDatasetView(sqlite3* db, bool attached);
std::optional<std::filesystem::path> readBinding(sqlite3* db);
void checkInventoryVersion(sqlite3* db, const char* query);

} // namespace chart::feature_store_detail
