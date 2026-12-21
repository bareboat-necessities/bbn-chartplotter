/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/index.hpp"

namespace chart::feature_store_detail {

bool verifySearchRows(const Statement& rows, View extensions, sqlite3_int64 expected, std::stop_token stop) {
    Xxh64 hash;
    while (rows.row()) {
        checkStop(stop);
        try {
            hashSearchRow(hash, rows.integer(0), rows.symbolView(1), rows.symbolView(2), rows.literal(3),
                          rows.bytes(4), rows.integer(5));
        } catch (const std::runtime_error&) {
            return false;
        }
    }
    hashPart(hash, extensions);
    return std::bit_cast<sqlite3_int64>(hash.value()) == expected;
}

// The FTS5 delete command requires the exact original text. Verify each
// generation before issuing deletes. Both passes stream the ordinal index
// in the same write transaction, with no sort or retained field buffers.
// `forms` charges its decompressor once it meets a compressed payload.
void removeDatasets(sqlite3* db, StoredForms& forms, const std::string& selected,
                    std::initializer_list<std::string_view> keys, std::stop_token stop) {
    const auto bind = [&](const Statement& statement) {
        int i = 0;
        for (auto key : keys) statement.bind(++i, key);
    };
    const auto project = [&](bool removing) {
        const Statement datasets(db, "SELECT id, extensions, search_digest FROM dataset" +
                                    (removing ? " WHERE id IN (" + selected + ')' : std::string{}));
        if (removing) bind(datasets);
        const Statement rows(db, R"sql(
            SELECT f.id, f.type, f.source_type, f.name, coalesce(f.payload,p.payload), f.workspace
            FROM dataset_record f LEFT JOIN dataset_record p
                ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1
            WHERE f.dataset_id=?1 AND f.name IS NOT NULL ORDER BY f.ordinal
        )sql");
        const Statement change(db, removing
            ? "INSERT INTO feature_text(feature_text,rowid,type,source_type,name,attributes) "
              "VALUES ('delete', ?1, ?2, ?3, ?4, ?5)"
            : "INSERT INTO feature_text(rowid,type,source_type,name,attributes) VALUES (?1, ?2, ?3, ?4, ?5)");
        FeatureVocabulary vocabulary;
        while (datasets.row()) {
            checkStop(stop);
            const auto dictionary = datasets.bytes(1);
            rows.bind(1, datasets.integer(0));
            if (!verifySearchRows(rows, dictionary, datasets.integer(2), stop)) {
                if (removing) return false;
                invalidModel();
            }
            rows.reset();
            rows.bind(1, datasets.integer(0));
            const ExtensionView extensions(dictionary);
            while (rows.row()) {
                checkStop(stop);
                ChartFeature record;
                decodeFields(record, rows.bytes(4), extensions, rows.integer(5), forms);
                change.bind(1, rows.integer(0));
                change.bind(2, rows.symbolView(1));
                change.bind(3, rows.symbolView(2));
                change.bind(4, rows.literal(3));
                std::string text;
                indexText(record, text);
                change.bind(5, text);
                change.run();
            }
            rows.reset();
        }
        return true;
    };
    const bool complete = project(true);
    for (const auto& sql : {"DELETE FROM feature_extent WHERE id IN (SELECT id FROM dataset_record "
                            "WHERE name IS NOT NULL AND dataset_id IN (" + selected + "))",
                            "DELETE FROM dataset WHERE id IN (" + selected + ')'}) {
        const Statement remove(db, sql);
        bind(remove);
        remove.run();
    }
    if (!complete) {
        // Contentless FTS has no backing text for its own rebuild command.
        // Reconstruct every surviving document in the caller's transaction.
        checkStop(stop);
        execute(db, "INSERT INTO feature_text(feature_text) VALUES ('delete-all')");
        project(false);
    }
}

} // namespace chart::feature_store_detail

namespace chart {

using namespace feature_store_detail;

void FeatureStore::removeOlderMembers(std::string_view source, std::string_view fingerprint) {
    for (auto& shard : shards_) shard->removeOlderMembers(source, fingerprint);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    impl_->commitShared();
    Transaction transaction(db, false);
    removeDatasets(db, impl_->forms, "SELECT id FROM dataset WHERE source=?1 AND fingerprint<>?2 AND managed=0",
                   {source, fingerprint});
    transaction.commit();
}

bool FeatureStore::collectRetired(std::string_view fingerprint) {
    if (!shards_.empty()) {
        bool complete = true;
        for (auto& shard : shards_) complete &= shard->collectRetired(fingerprint);
        return complete;
    }
    const std::lock_guard lock(impl_->mutex);
    if (!impl_->attached) throw std::logic_error("A generation inventory is required to collect indexed charts");
    auto* db = impl_->database.get();
    impl_->commitShared();
    Transaction transaction(db, false);
    const Statement keep(db, R"sql(
        SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r
        ON r.id=h.active OR r.id=h.previous WHERE h.collection='installed' AND r.fingerprint=?1 LIMIT 1
    )sql");
    keep.bind(1, fingerprint);
    if (keep.row()) return false;
    // An adopted standalone dataset remains a usable fallback until its first
    // managed successor becomes active, even if that preparation is abandoned.
    const std::string selected = R"sql(
        SELECT d.id FROM dataset d WHERE d.fingerprint=?1 AND (d.managed=1 OR (d.managed=2 AND (EXISTS (
            SELECT 1 FROM generation_inventory.head h JOIN generation_inventory.revision r ON h.active=r.id
            WHERE h.collection='installed' AND r.source=d.source AND r.member=d.member
        ) OR (d.member<>'' AND EXISTS (
            SELECT 1 FROM generation_inventory.catalogue c WHERE c.collection='local-archive:' || d.source
        )))))
    )sql";
    removeDatasets(db, impl_->forms, selected, {fingerprint});
    const Statement remaining(db, "SELECT 1 FROM dataset WHERE managed<>0 AND fingerprint=?1 LIMIT 1");
    remaining.bind(1, fingerprint);
    const bool collected = !remaining.row();
    transaction.commit();
    return collected;
}

} // namespace chart
