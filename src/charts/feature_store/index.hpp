/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/forms.hpp"
#include "util/xxhash64.hpp"

namespace chart::feature_store_detail {

std::string attributesJson(const std::vector<FeatureAttribute>& attributes);
std::string_view nameOf(const ChartFeature& feature);
void indexText(const ChartFeature& record, std::string& text);
bool validExtent(const FeatureQueryExtent& extent);
void hashSearchRow(Xxh64& hash, sqlite3_int64 id, std::string_view type, std::string_view source,
                   std::string_view name, View payload, sqlite3_int64 workspace);
void removeDatasets(sqlite3* db, StoredForms& forms, const std::string& selected,
                    std::initializer_list<std::string_view> keys, std::stop_token stop = {});
std::optional<std::uint64_t> generationOrder(sqlite3* db, std::string_view source, std::string_view member,
                                             std::string_view fingerprint, bool managedOnly = false);

void hashPart(Xxh64& hash, const auto& part) {
    const std::uint64_t bytes = part.size();
    hash.add(&bytes, sizeof(bytes));
    if (bytes) hash.add(part.data(), bytes);
}

} // namespace chart::feature_store_detail
