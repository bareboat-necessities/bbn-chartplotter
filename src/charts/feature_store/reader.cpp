/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/feature_store/impl.hpp"
#include "charts/feature_store/query.hpp"
#include <charconv>
#include <map>
#include <numeric>
#include <tuple>
#include <unordered_set>

namespace chart::feature_store_detail {

RecordKind recordKind(sqlite3_int64 value) {
    if (value < 0 || value > static_cast<sqlite3_int64>(RecordKind::spatial)) invalidModel();
    return static_cast<RecordKind>(value);
}

void decodeFields(ChartFeature& feature, View bytes, const ExtensionView& extensions, sqlite3_int64 workspace,
                  StoredForms& forms) {
    if (workspace < 0 || static_cast<std::uint64_t>(workspace) > feature_model_codec::maxDecodedBytes) invalidModel();
    ModelReader reader(forms.payload(bytes), &extensions, static_cast<std::size_t>(workspace));
    feature_model_codec::readFields(reader, feature);
    reader.finish();
}

FeatureSearchResult summary(const Statement& result) {
    FeatureSearchResult item{result.text(0), result.text(1), result.text(2), result.text(3), result.symbol(4),
        result.symbol(5), result.text(6), {}, result.text(11)};
    if (!result.null(7)) {
        FeatureQueryExtent extent{result.exact(7), result.exact(8), result.exact(9), result.exact(10)};
        if (validExtent(extent) && extent.west <= extent.east) item.extent = extent;
    }
    return item;
}

std::string phrase(std::string_view text) {
    std::string result{"\""};
    for (char character : text) {
        if (character == '"') result += '"';
        result += character;
    }
    return result + '"';
}

std::string windowList(std::span<const FeatureQueryExtent> boxes) {
    std::string list;
    const auto add = [&](double south, double north, double west, double east) {
        char separator = '[';
        list += list.empty() ? '[' : ',';
        for (const double value : {south, north, west, east}) {
            std::array<char, 32> text;
            list += separator;
            list.append(text.data(), std::to_chars(text.data(), text.data() + text.size(), value).ptr);
            separator = ',';
        }
        list += ']';
    };
    for (const auto& box : boxes) {
        if (box.west <= box.east) {
            add(box.south, box.north, box.west, box.east);
        } else {
            add(box.south, box.north, box.west, 180);
            add(box.south, box.north, -180, box.east);
        }
    }
    if (!list.empty()) list += ']';
    return list;
}

// Parameters are numbered the same way across optional clauses. SQLite allows
// a numbered parameter to follow an unused position.
std::string matching(const FeatureSearch& query, std::string_view additionalJoin, bool active,
                     bool wrappedGeometry, bool windows) {
    // Navigation only. On wider or wrapped windows the second scan can
    // cost more than it saves. See tools/storage/spatial_probes.py.
    const bool local = active && wrappedGeometry && query.extent && !windows &&
        query.extent->west <= query.extent->east && query.extent->east <= query.extent->west + 0.02 + 1e-12;
    const bool joined = local || windows;
    std::string result = joined
        ? " FROM (" + std::string(windows ? windowBoxes : localBoxes) + ") e CROSS JOIN dataset_record f ON f.id=e.id"
          " JOIN dataset d ON d.id=f.dataset_id "
        : std::string(features);
    result += additionalJoin;
    if (query.extent && !joined) result += " JOIN feature_extent e ON e.id = f.id";
    if (!query.text.empty()) result += " JOIN feature_text t ON t.rowid = f.id";
    result += " WHERE f.name IS NOT NULL";
    // Evaluate visibility once per dataset. Unary + disqualifies the
    // dataset_id index here so a small viewport still starts at the R-tree.
    if (active) result += " AND +f.dataset_id IN (SELECT id FROM visible_dataset)";
    if (query.extent && !joined) {
        result += " AND e.north >= ?1 AND e.south <= ?2";
        result += query.extent->west <= query.extent->east
            ? (wrappedGeometry ? " AND ((e.east >= ?3 AND e.west <= ?4) OR e.east - e.west > 180)"
                               : " AND e.east >= ?3 AND e.west <= ?4")
            : (wrappedGeometry ? " AND (e.east >= ?3 OR e.west <= ?4 OR e.east - e.west > 180)"
                               : " AND (e.east >= ?3 OR e.west <= ?4)");
    }
    if (!query.type.empty()) {
        // Repeat the partial-index predicate in each OR arm so SQLite
        // can use both class indexes for a type-only lookup.
        result += " AND ((f.type=?5 AND f.name IS NOT NULL) OR (f.source_type=?5 AND f.name IS NOT NULL))";
    }
    if (!query.text.empty()) result += " AND feature_text MATCH ?6";
    return result;
}

void bindQuery(const Statement& rows, const FeatureSearch& query) {
    if (query.extent) {
        rows.bind(1, query.extent->south);
        rows.bind(2, query.extent->north);
        rows.bind(3, query.extent->west);
        rows.bind(4, query.extent->east);
    }
    if (!query.type.empty()) rows.bindSymbol(5, query.type);
    if (!query.text.empty()) rows.bind(6, phrase(query.text));
}

ChartFeature readRecord(const Statement& row, const ExtensionView& extensions, StoredForms& forms,
                        bool attributes, bool geometry) {
    ChartFeature record;
    record.kind = recordKind(row.integer(1));
    record.sourceId = row.identifier(2);
    record.sourceType = row.name(3);
    record.type = row.name(4);
    record.conversion = row.symbolView(5);
    if (attributes) decodeFields(record, row.bytes(6), extensions, row.integer(14), forms);
    if (geometry) record.geometry = forms.geometry(row, 7, 15, 16, 17, 0);
    if (!row.null(8)) record.bounds = FeatureBounds{row.exact(8), row.exact(9), row.exact(10), row.exact(11)};
    record.scaleMinimum = row.exact(12);
    record.scaleMaximum = row.exact(13);
    return record;
}

FeatureLink readLink(const Statement& row) {
    return {recordKind(row.integer(2)), row.name(3), row.identifier(4), row.name(5), row.name(6)};
}

template <class Consume>
void replayRecords(sqlite3* db, const DatasetSnapshot& snapshot, std::size_t count, StoredForms& forms,
                   const Consume& consume, std::stop_token stop = {}, std::optional<RecordKind> kind = {},
                   std::span<const std::string_view> sourceTypes = {},
                   ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {},
                   const ChartClassFilter& select = {}) {
    FeatureVocabulary vocabulary;
    const auto checkReplayStop = [&] {
        checkStop(stop);
        checkStop(replayStop);
    };
    checkReplayStop();
    std::string filter = kind ? " AND r.record_kind = ?2" : "";
    const int firstType = kind ? 3 : 2;
    if (!sourceTypes.empty()) {
        if (sourceTypes.size() > static_cast<std::size_t>(sqlite3_limit(db, SQLITE_LIMIT_VARIABLE_NUMBER, -1) - firstType + 1)) {
            throw std::invalid_argument("Too many source record types for feature replay");
        }
        filter += " AND r.source_type IN (";
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) {
            if (i != 0) filter += ',';
            filter += '?' + std::to_string(firstType + i);
        }
        filter += ')';
    }
    const auto bind = [&](const Statement& statement) {
        statement.bind(1, snapshot.id());
        if (kind) statement.bind(2, static_cast<sqlite3_int64>(*kind));
        for (int i = 0; i < static_cast<int>(sourceTypes.size()); ++i) statement.bindSymbol(firstType + i, sourceTypes[i]);
    };
    std::size_t expected = count;
    if (!filter.empty()) {
        // Ordinals are unique in this generation. Their endpoints and total
        // still have to describe the complete sequence during filtered replay.
        const Statement cardinality(db, "SELECT count(*), count(CASE WHEN 1" + filter + R"sql( THEN 1 END),
                coalesce(min(ordinal), 0), coalesce(max(ordinal), -1)
            FROM dataset_record r WHERE dataset_id = ?1
        )sql");
        bind(cardinality);
        const auto total = static_cast<sqlite3_int64>(count);
        if (!cardinality.row() || cardinality.integer(0) != total || cardinality.integer(2) != 0 ||
            cardinality.integer(3) != total - 1) invalidModel();
        expected = static_cast<std::size_t>(cardinality.integer(1));
        checkReplayStop();
    }
    const Statement records(db, std::string(recordSelect) + filter + " ORDER BY r.ordinal");
    bind(records);
    std::optional<Statement> links;
    if (associations == ChartRecordLinks::required) {
        links.emplace(db, std::string(linksSelect) + (!filter.empty() ? R"sql(
            AND EXISTS (SELECT 1 FROM dataset_record r WHERE r.dataset_id = dataset_link.dataset_id
                        AND r.ordinal = dataset_link.record_ordinal
        )sql" + filter + ')' : "") + " ORDER BY record_ordinal, ordinal");
        bind(*links);
    }
    bool hasLink = links && links->row();
    const auto& extensions = snapshot.extensions();
    const StoredForms::EdgeScope edges(forms);
    sqlite3_int64 previousOrdinal = -1;
    std::size_t visited = 0;
    while (records.row()) {
        checkReplayStop();
        const auto recordOrdinal = records.integer(0);
        if (visited >= expected || recordOrdinal <= previousOrdinal ||
            static_cast<std::uint64_t>(recordOrdinal) >= count ||
            (filter.empty() && recordOrdinal != static_cast<sqlite3_int64>(visited))) invalidModel();
        const bool selected = !select || select(records.symbolView(3), records.symbolView(4));
        auto record = selected ? readRecord(records, extensions, forms) : ChartFeature{};
        sqlite3_int64 linkOrdinal{};
        while (hasLink && links->integer(0) == recordOrdinal) {
            checkReplayStop();
            if (links->integer(1) != linkOrdinal++) invalidModel();
            if (selected) record.links.push_back(readLink(*links));
            hasLink = links->row();
        }
        if (hasLink && links->integer(0) < recordOrdinal) invalidModel();
        if (selected) consume(std::move(record), static_cast<std::size_t>(recordOrdinal) + 1);
        previousOrdinal = recordOrdinal;
        ++visited;
    }
    checkReplayStop();
    if (visited != expected || hasLink) invalidModel();
}

std::optional<ChartDataset> loadDataset(sqlite3* db, const DatasetSnapshot& snapshot, StoredForms& forms) {
    const auto count = snapshot.recordCount();
    if (!count) return std::nullopt;
    ChartDataset dataset{snapshot.metadata(), {}};
    replayRecords(db, snapshot, *count, forms, [&](ChartFeature&& record, std::size_t) {
        dataset.features.push_back(std::move(record));
    });
    return dataset;
}

} // namespace chart::feature_store_detail

namespace chart {

using namespace feature_store_detail;

bool FeatureStore::contains(std::string_view source, std::string_view member, std::string_view fingerprint) const {
    if (!shards_.empty()) return route(source, member).contains(source, member, fingerprint);
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), source, member, fingerprint).has_value();
}

bool FeatureStore::containsManaged(const DatasetVersionRef& version) const {
    return managedRecordOrder(version).has_value();
}

std::optional<std::uint64_t> FeatureStore::managedRecordOrder(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).managedRecordOrder(version);
    const std::lock_guard lock(impl_->mutex);
    return generationOrder(impl_->database.get(), version.source, version.member, version.fingerprint, true);
}

std::vector<std::uint64_t> FeatureStore::managedRecordOrders(std::string_view fingerprint) const {
    if (!shards_.empty()) {
        std::vector<std::uint64_t> all;
        for (const auto& shard : shards_) {
            const auto orders = shard->managedRecordOrders(fingerprint);
            all.insert(all.end(), orders.begin(), orders.end());
        }
        return all;
    }
    const std::lock_guard lock(impl_->mutex);
    const Statement rows(impl_->database.get(), "SELECT record_order FROM dataset WHERE fingerprint=?1 AND managed<>0");
    rows.bind(1, fingerprint);
    std::vector<std::uint64_t> orders;
    while (rows.row()) orders.push_back(std::bit_cast<std::uint64_t>(rows.integer(0)));
    return orders;
}

std::vector<FeatureSearchResult> FeatureStore::search(const FeatureSearch& query) const {
    if (!shards_.empty()) {
        return queryShards(shards_, query.limit, [&](const FeatureStore& store) { return store.search(query); },
            [](const FeatureSearchResult& a, const FeatureSearchResult& b) {
                return std::tie(a.rank, a.cell, a.sourceId, a.source, a.member) <
                       std::tie(b.rank, b.cell, b.sourceId, b.source, b.member);
            });
    }
    if (query.extent && !validExtent(*query.extent)) throw std::invalid_argument("Invalid feature search extent");
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const auto order = query.text.empty() ? " ORDER BY d.cell, f.source_id, f.id" :
                                          " ORDER BY rank, d.cell, f.source_id, f.id";
    const auto condition = query.text.empty() && query.type.empty() ? " AND +f.record_kind=0" : "";
    const Statement rows(impl_->database.get(), "SELECT " + std::string(summaries) + (query.text.empty() ? ",0" : ",rank") +
                         ", f.record_kind, f.id" + matching(query) + condition + order + " LIMIT ?7", &impl_->statements);
    bindQuery(rows, query);
    rows.bind(7, static_cast<sqlite3_int64>(std::min<std::size_t>(query.limit, std::numeric_limits<sqlite3_int64>::max())));
    std::vector<FeatureSearchResult> result;
    std::map<sqlite3_int64, double> information;
    while (rows.row()) {
        if (recordKind(rows.integer(13)) == RecordKind::information) {
            information.emplace(rows.integer(14), rows.real(12));
            continue;
        }
        result.push_back(summary(rows));
        result.back().rank = rows.real(12);
    }
    if (information.empty()) return result;
    // Contacts, hours and notices have no position. Return the features that refer to them.
    std::string ids;
    for (const auto& [id, rank] : information) ids += (ids.empty() ? "" : ",") + std::to_string(id);
    const Statement references(impl_->database.get(), "SELECT " + std::string(summaries) + ", i.id FROM dataset_link l"
        " CROSS JOIN dataset_record i ON i.dataset_id=l.dataset_id AND i.record_kind=1 AND i.source_id=l.target_id"
        " CROSS JOIN dataset_record f ON f.dataset_id=l.dataset_id AND f.ordinal=l.record_ordinal"
        " CROSS JOIN dataset d ON d.id=l.dataset_id"
        " WHERE l.dataset_id IN (SELECT dataset_id FROM dataset_record WHERE id IN (" + ids + ")) AND l.target_kind=1"
        " AND i.id IN (" + ids + ") AND f.record_kind=0 AND f.name IS NOT NULL");
    while (references.row()) {
        auto item = summary(references);
        item.rank = information.at(references.integer(12));
        const auto same = std::ranges::find_if(result, [&](const auto& other) {
            return std::tie(item.source, item.member, item.sourceId) == std::tie(other.source, other.member, other.sourceId);
        });
        if (same == result.end()) result.push_back(std::move(item));
        else same->rank = std::min(same->rank, item.rank);
    }
    std::ranges::stable_sort(result, {}, &FeatureSearchResult::rank);
    if (result.size() > query.limit) result.resize(query.limit);
    return result;
}

std::optional<StoredFeature> FeatureStore::feature(std::string_view source, std::string_view member,
                                                   std::string_view sourceId) const {
    if (!shards_.empty()) return route(source, member).feature(source, member, sourceId);
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const Statement row(impl_->database.get(), "SELECT " + std::string(summaries) +
        ", coalesce(f.payload,p.payload), d.extensions, f.geometry, f.scale_minimum, f.scale_maximum, f.workspace, f.wkb_bytes"
        ", CASE WHEN f.wkb_bytes < 0 THEN p.geometry END, f.dataset_id, f.ordinal" +
        std::string(features) +
        " LEFT JOIN dataset_record p ON p.id=f.owner AND p.dataset_id=f.dataset_id AND p.ordinal=f.ordinal-1"
        " JOIN visible_dataset v ON v.id=d.id WHERE d.source=?1 AND d.member=?2 AND f.source_id=?3"
        " AND f.record_kind=0 AND f.name IS NOT NULL LIMIT 2");
    row.bind(1, source);
    row.bind(2, member);
    row.bind(3, sourceId);
    if (!row.row()) return std::nullopt;
    ChartFeature model;
    decodeFields(model, row.bytes(12), ExtensionView(row.bytes(13)), row.integer(17), impl_->forms);
    StoredFeature result{summary(row), attributesJson(model.attributes), attributesJson(model.sourceAttributes),
                         impl_->forms.geometry(row, 14, 18, 19, 20, 21), row.exact(15), row.exact(16)};
    if (row.row()) return std::nullopt;
    return result;
}

std::optional<ChartDataset> FeatureStore::dataset(std::string_view source, std::string_view member) const {
    if (!shards_.empty()) return route(source, member).dataset(source, member);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const auto active = impl_->beginVisibleRead();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, source, member), impl_->forms);
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(std::string_view source, std::string_view member) const {
    if (!shards_.empty()) return route(source, member).metadata(source, member);
    const std::lock_guard lock(impl_->mutex);
    const auto active = impl_->beginVisibleRead();
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, source, member);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<StoredDatasetMetadata> FeatureStore::metadata(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).metadata(version);
    const std::lock_guard lock(impl_->mutex);
    const DatasetSnapshot snapshot(impl_->database.get(), impl_->statements, version.source, version.member,
                                   version.fingerprint);
    if (!snapshot.available()) return std::nullopt;
    return snapshot.summary();
}

std::optional<ChartDataset> FeatureStore::dataset(const DatasetVersionRef& version) const {
    if (!shards_.empty()) return route(version.source, version.member).dataset(version);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    return loadDataset(db, DatasetSnapshot(db, impl_->statements, version.source, version.member,
                                           version.fingerprint), impl_->forms);
}

std::optional<ChartRecordSource> FeatureStore::records(const DatasetVersionRef& version, std::stop_token stop,
                                                      std::size_t cacheLimitKiB) const {
    if (!shards_.empty()) return route(version.source, version.member).records(version, stop, cacheLimitKiB);
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const auto* filename = sqlite3_db_filename(db, "main");
    if (!filename || !*filename) throw std::logic_error("Record replay requires a file-backed feature store");
    const Options options{cacheLimitKiB ? std::min(impl_->pageCacheKiB, cacheLimitKiB) : impl_->pageCacheKiB,
                          impl_->resources};
    const auto replay = [version, stop, path = std::filesystem::path(filename), options](
                            const auto& consume, std::optional<RecordKind> kind = {},
                            std::span<const std::string_view> sourceTypes = {},
                            ChartRecordLinks associations = ChartRecordLinks::required, std::stop_token replayStop = {},
                            const ChartClassFilter& select = {}) {
        checkStop(stop);
        checkStop(replayStop);
        // Run long record scans on their own bounded read connection. Consumers
        // may stage another generation in the source store during replay.
        const Impl reader(path, Mode::readOnly, options, true);
        const auto db = reader.database.get();
        const DatasetSnapshot snapshot(db, reader.statements, version.source, version.member, version.fingerprint);
        const auto count = snapshot.recordCount();
        if (!count) throw std::runtime_error("Chart feature records were retired before replay");
        replayRecords(db, snapshot, *count, reader.forms, consume, stop, kind, sourceTypes, associations, replayStop,
                      select);
    };
    return ChartRecordSource{snapshot.metadata(),
        [replay](const ChartRecordConsumer& consume) {
            replay([&](const ChartFeature& record, std::size_t) { consume(record); });
        },
        [replay](RecordKind kind, const IndexedChartRecordConsumer& consume, const ChartClassFilter& select) {
            replay(consume, kind, {}, ChartRecordLinks::required, {}, select);
        },
        [replay](std::span<const std::string_view> types, ChartRecordLinks associations,
                 const IndexedChartRecordConsumer& consume, std::stop_token replayStop) {
            replay(consume, std::nullopt, types, associations, replayStop);
        }};
}

std::optional<ChartFeature> FeatureStore::record(const DatasetVersionRef& version, const ChartRecordKey& key) const {
    if (!shards_.empty()) return route(version.source, version.member).record(version, key);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto found = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (found.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.record(found.ordinal);
}

std::optional<ChartFeature> FeatureStore::metadataRecord(const DatasetVersionRef& version,
    const ChartRecordKey& key, ResourceReservation& workspace, std::stop_token stop) const {
    auto records = metadataRecords(version, {&key, 1}, workspace, stop);
    return std::move(records.front());
}

std::vector<std::optional<ChartFeature>> FeatureStore::metadataRecords(const DatasetVersionRef& version,
    std::span<const ChartRecordKey> keys, ResourceReservation& workspace, std::stop_token stop) const {
    if (keys.size() > 64) throw std::invalid_argument("Linked metadata batch exceeds 64 records");
    checkStop(stop);
    if (keys.empty()) return {};
    if (!shards_.empty()) return route(version.source, version.member).metadataRecords(version, keys, workspace, stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    std::vector<std::optional<ChartFeature>> result(keys.size());
    if (!snapshot.recordCount()) return result;

    // Drive the identity index with the small input list. Keep the same
    // primitive ID and symbol bindings as RecordLookup::locate. Preflight
    // sizes before reading any payload, even on corrupt or ambiguous keys.
    std::string sql = "WITH wanted(n,kind,id,layer) AS (VALUES ";
    for (std::size_t i = 0; i < keys.size(); ++i) {
        if (i) sql += ',';
        sql += "(" + std::to_string(i) + ",?,?,?)";
    }
    sql += R"sql()
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry), 0), r.header_bytes, w.n, r.ordinal
        FROM wanted w CROSS JOIN dataset_record r
        WHERE r.dataset_id = ? AND r.record_kind = w.kind AND r.source_id = w.id
          AND (w.layer IS NULL OR r.source_type = w.layer)
    )sql";
    const Statement size(db, sql, snapshot.statements());
    int index = 1;
    for (const auto& key : keys) {
        size.bind(index++, static_cast<sqlite3_int64>(key.kind));
        size.bindId(index++, key.kind, key.sourceId);
        if (!key.sourceType.empty()) size.bindSymbol(index, key.sourceType);
        ++index;
    }
    size.bind(index, snapshot.id());
    struct Match {
        sqlite3_int64 ordinal{};
        std::size_t bytes{};
        bool ambiguous{};
    };
    std::vector<Match> matches(keys.size());
    while (size.row()) {
        checkStop(stop);
        auto& match = matches.at(static_cast<std::size_t>(size.integer(3)));
        if (match.bytes) match.ambiguous = true;
        else match = {size.integer(4), recordWorkspace(size, 2048, {1, 12, 2}), false};
    }
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto held = workspace.bytes();
    try {
        for (std::size_t i = 0; i < keys.size(); ++i) {
            checkStop(stop);
            const auto& match = matches[i];
            if (match.ambiguous || !match.bytes) continue;
            if (match.bytes > 1024 * 1024 || !workspace.tryGrow(match.bytes))
                throw ResourcePressure("Linked chart metadata working memory");
            result[i] = lookup.record(match.ordinal, false);
        }
        return result;
    } catch (...) {
        workspace.shrink(held);
        throw;
    }
}

std::optional<ChartFeature> FeatureStore::recordAtOrdinal(const DatasetVersionRef& version, std::size_t ordinal) const {
    if (!shards_.empty()) return route(version.source, version.member).recordAtOrdinal(version, ordinal);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot, impl_->forms).record(static_cast<sqlite3_int64>(ordinal));
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          const ChartRecordKey& key) const {
    if (!shards_.empty()) return route(version.source, version.member).resolveLinks(version, key);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    if (!snapshot.recordCount()) return std::nullopt;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const auto source = lookup.locate(key.kind, key.sourceId, key.sourceType);
    if (source.resolution != LinkResolution::resolved) return std::nullopt;
    return lookup.resolveLinks(source.ordinal);
}

std::optional<std::vector<ResolvedFeatureLink>> FeatureStore::resolveLinks(const DatasetVersionRef& version,
                                                                          std::size_t ordinal) const {
    if (!shards_.empty()) return route(version.source, version.member).resolveLinks(version, ordinal);
    const std::lock_guard lock(impl_->mutex);
    const auto db = impl_->database.get();
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;
    return RecordLookup(db, snapshot, impl_->forms).resolveLinks(static_cast<sqlite3_int64>(ordinal));
}

std::optional<StoredInspection> FeatureStore::inspect(const DatasetVersionRef& version,
    std::size_t ordinal, std::optional<std::size_t> firstLink, std::size_t byteBudget, std::stop_token stop,
    InspectionLinkFilter filter, bool includeGeometry) const {
    if (!shards_.empty())
        return route(version.source, version.member).inspect(version, ordinal, firstLink, byteBudget, stop, filter, includeGeometry);
    checkStop(stop);
    const std::lock_guard lock(impl_->mutex);
    auto* db = impl_->database.get();
    const sqlite::Progress progress(db, 256, stop);
    const DatasetSnapshot snapshot(db, impl_->statements, version.source, version.member, version.fingerprint);
    const auto count = snapshot.recordCount();
    if (!count || ordinal >= *count) return std::nullopt;

    StoredInspection result;
    const auto admit = [&](std::size_t bytes, std::size_t factor = 1) {
        if (bytes > (byteBudget - result.bytesUsed) / factor) {
            result.limited = true;
            return false;
        }
        result.bytesUsed += bytes * factor;
        return true;
    };
    // Check SQLite lengths before copying an optional payload out of its
    // row. Include headroom for decoded attributes and GDAL/overlay geometry.
    const Statement size(db, R"sql(
        SELECT r.workspace, coalesce(abs(r.wkb_bytes), length(r.geometry), 0), r.header_bytes
        FROM dataset_record r
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    const Statement record(db, R"sql(
        SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
            CASE WHEN ?3 THEN coalesce(r.payload,p.payload) END, CASE WHEN ?4 THEN r.geometry END,
            r.west, r.south, r.east, r.north, r.scale_minimum, r.scale_maximum, r.workspace,
            CASE WHEN ?4 THEN r.wkb_bytes END, CASE WHEN ?4 AND r.wkb_bytes < 0 THEN p.geometry END, r.dataset_id
        FROM dataset_record r LEFT JOIN dataset_record p
            ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
        WHERE r.dataset_id = ?1 AND r.ordinal = ?2
    )sql", snapshot.statements());
    const auto read = [&](sqlite3_int64 identity, bool includeGeometry) -> std::optional<InspectionRecord> {
        checkStop(stop);
        size.bind(1, snapshot.id());
        size.bind(2, identity);
        if (!size.row()) invalidModel();
        const auto payloadBytes = static_cast<std::size_t>(size.integer(0));
        const auto geometryBytes = static_cast<std::size_t>(size.integer(1));
        const auto headerBytes = static_cast<std::size_t>(size.integer(2));
        size.reset();
        if (!admit(sizeof(InspectionRecord) + 128) || !admit(headerBytes, 2)) return std::nullopt;
        const bool attributes = admit(payloadBytes);
        const bool geometry = includeGeometry && admit(geometryBytes, 12);
        record.bind(1, snapshot.id());
        record.bind(2, identity);
        record.bind(3, static_cast<sqlite3_int64>(attributes));
        record.bind(4, static_cast<sqlite3_int64>(geometry));
        if (!record.row()) invalidModel();
        FeatureVocabulary vocabulary;
        auto feature = readRecord(record, snapshot.extensions(), impl_->forms, attributes);
        record.reset();
        std::string name(nameOf(feature));
        return InspectionRecord{std::move(feature), std::move(name), !attributes,
                                includeGeometry && !geometry && geometryBytes > 0};
    };

    if (!firstLink) {
        result.record = read(static_cast<sqlite3_int64>(ordinal), includeGeometry);
        result.datasetAttributesOmitted = !admit(snapshot.sourceAttributeBytes());
        result.dataset = snapshot.summary(!result.datasetAttributesOmitted);
        return result;
    }

    result.dataset = snapshot.summary(false);
    constexpr std::size_t pageSize = 16;
    if (*firstLink > static_cast<std::size_t>(std::numeric_limits<sqlite3_int64>::max())) return result;
    const RecordLookup lookup(db, snapshot, impl_->forms);
    const Statement links(db, R"sql(
        SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role,
            192 + length(CAST(target_layer AS BLOB)) + length(CAST(target_id AS BLOB)) +
            length(CAST(association AS BLOB)) + length(CAST(role AS BLOB))
        FROM dataset_link WHERE dataset_id = ?1 AND record_ordinal = ?2 AND ordinal >= ?3
            AND (?5 = 0 OR target_kind IN (1, 2) OR target_layer IN (?6, ?7))
        ORDER BY ordinal LIMIT ?4
    )sql", snapshot.statements());
    links.bind(1, snapshot.id());
    links.bind(2, static_cast<sqlite3_int64>(ordinal));
    links.bind(3, static_cast<sqlite3_int64>(*firstLink));
    links.bind(4, static_cast<sqlite3_int64>(pageSize + 1));
    const bool metadata = filter == InspectionLinkFilter::metadata;
    links.bind(5, static_cast<sqlite3_int64>(metadata));
    links.bindSymbol(6, "M_SREL");
    links.bindSymbol(7, "QualityOfSurvey");
    std::size_t examined{};
    while (links.row()) {
        checkStop(stop);
        if (links.integer(1) < 0) invalidModel();
        if (examined++ == pageSize) {
            result.nextLink = static_cast<std::size_t>(links.integer(1));
            break;
        }
        if (!admit(sizeof(InspectionLink) * 2 + sizeof(std::size_t) * 12) ||
            !admit(static_cast<std::size_t>(links.integer(7)), 2)) continue;
        auto link = readLink(links);
        const auto target = lookup.locate(link.kind, link.targetId, link.targetLayer);
        InspectionLink item{std::move(link), target.resolution, {}, {}};
        if (target.resolution == LinkResolution::resolved) {
            item.targetOrdinal = static_cast<std::size_t>(target.ordinal);
            item.target = read(target.ordinal, metadata && item.link.kind == RecordKind::spatial);
        }
        result.links.push_back(std::move(item));
    }
    return result;
}

} // namespace chart
