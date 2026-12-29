/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store/index.hpp"
#include <future>
#include <memory>

class OGRGeometry;

namespace chart::feature_store_detail {

inline constexpr std::string_view summaries = "d.source, d.member, d.cell, f.source_id, f.type, f.source_type, f.name, "
                                       "f.west, f.south, f.east, f.north, d.fingerprint";
inline constexpr std::string_view features = " FROM dataset_record f JOIN dataset d ON d.id = f.dataset_id ";
// The owner's packed geometry for a boundary stored as runs of its rings.
inline constexpr std::string_view derivedOwner = "CASE WHEN f.wkb_bytes < 0 THEN (SELECT o.geometry FROM dataset_record o"
    " WHERE o.id = f.owner AND o.dataset_id = f.dataset_id AND o.ordinal = f.ordinal - 1) END";
inline constexpr std::string_view geometryById = R"sql(
    SELECT r.geometry, r.wkb_bytes, CASE WHEN r.wkb_bytes < 0 THEN p.geometry END, r.dataset_id, r.ordinal
    FROM dataset_record r LEFT JOIN dataset_record p
        ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
    WHERE r.id = ?1
)sql";

// Every stored box wider than 180 degrees spans Greenwich. Its geometry
// may wrap across the date line into the tile even if the box misses it.
// The second scan includes only these additional hits.
inline constexpr auto localBoxes = R"sql(
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= ?3 AND west <= ?4
    UNION ALL
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= 0 AND west <= 0
        AND east - west > 180 AND (east < ?3 OR west > ?4)
)sql";

// The same for a list of windows within that extent, as JSON arrays of south,
// north, west and east. No window crosses the date line.
inline constexpr auto windowBoxes = R"sql(
    SELECT e.id FROM json_each(?12) w CROSS JOIN feature_extent e
        ON e.north >= json_extract(w.value, '$[0]') AND e.south <= json_extract(w.value, '$[1]')
        AND e.east >= json_extract(w.value, '$[2]') AND e.west <= json_extract(w.value, '$[3]')
    UNION
    SELECT id FROM feature_extent WHERE north >= ?1 AND south <= ?2 AND east >= 0 AND west <= 0 AND east - west > 180
)sql";
std::string windowList(std::span<const FeatureQueryExtent> boxes);

std::string matching(const FeatureSearch& query, std::string_view additionalJoin = {}, bool active = true,
                     bool wrappedGeometry = false, bool windows = false);
void bindQuery(const Statement& rows, const FeatureSearch& query);
FeatureSearchResult summary(const Statement& result);
// The extent around a circle, a little larger than exact.
FeatureQueryExtent searchExtent(double lon, double lat, double metres);
// Empty for geometry that GDAL cannot read.
std::unique_ptr<OGRGeometry> readGeometry(std::span<const std::uint8_t> geometry);

// Holding this row open keeps record and link reads in one SQLite snapshot.
class DatasetSnapshot {
public:
    DatasetSnapshot(sqlite3* db, ReadStatements& statements, std::string_view source, std::string_view member,
                    std::optional<std::string_view> fingerprint = {})
        : statements_(statements), row_(db, std::string(R"sql(
             SELECT d.id, d.fingerprint, d.standard, d.cell, d.edition, d.update_number, d.producer,
                 d.horizontal_crs, d.depth_units, d.elevation_units, d.depth_datum, d.elevation_datum,
                 d.compilation_scale, d.usage_band,
                 d.record_count, d.source_attributes, d.attribute_workspace, d.extensions FROM dataset d
        )sql") +
             (fingerprint ? "" : " JOIN visible_dataset v ON v.id = d.id") +
             " WHERE d.source = ?1 AND d.member = ?2 AND (?3 IS NULL OR d.fingerprint = ?3)", &statements),
          source_(source), member_(member) {
        row_.bind(1, source);
        row_.bind(2, member);
        if (fingerprint) row_.bind(3, *fingerprint);
        available_ = row_.row();
    }

    ReadStatements* statements() const { return &statements_; }
    bool available() const { return available_; }
    sqlite3_int64 id() const { return row_.integer(0); }
    std::optional<std::size_t> recordCount() const {
        if (!available_ || row_.null(14)) return std::nullopt;
        const auto count = row_.integer(14);
        if (count < 0 || static_cast<std::uint64_t>(count) > std::numeric_limits<std::size_t>::max()) invalidModel();
        return static_cast<std::size_t>(count);
    }
    const ExtensionView& extensions() const {
        if (!extensions_) extensions_.emplace(row_.bytes(17));
        return *extensions_;
    }
    std::size_t sourceAttributeBytes() const {
        const auto bytes = row_.integer(16);
        if (bytes < 0 || static_cast<std::uint64_t>(bytes) > feature_model_codec::maxDecodedBytes) invalidModel();
        return static_cast<std::size_t>(bytes);
    }
    DatasetMetadata metadata(bool includeSourceAttributes = true) const {
        const auto standard = row_.symbol(2);
        if (standard != "S-57" && standard != "S-101") invalidModel();
        DatasetMetadata metadata{standard == "S-101" ? EncStandard::s101 : EncStandard::s57,
            row_.text(3), row_.text(4), row_.text(5), row_.text(6), row_.symbol(7), row_.symbol(8), row_.symbol(9),
            row_.symbol(10), row_.symbol(11), asUnsigned(12), asUnsigned(13), {}};
        if (includeSourceAttributes && !row_.null(15)) {
            ModelReader reader(row_.bytes(15), &extensions(), sourceAttributeBytes());
            if (reader.byte() != feature_model_codec::modelVersion) invalidModel();
            metadata.sourceAttributes = reader.attributes();
            reader.finish();
        }
        return metadata;
    }
    StoredDatasetMetadata summary(bool includeSourceAttributes = true) const {
        return {{std::string(source_), std::string(member_), row_.text(1)}, metadata(includeSourceAttributes), recordCount()};
    }

private:
    unsigned asUnsigned(int column) const {
        const auto value = row_.integer(column);
        if (value < 0 || value > std::numeric_limits<unsigned>::max()) invalidModel();
        return static_cast<unsigned>(value);
    }

    ReadStatements& statements_;
    Statement row_;
    mutable std::optional<ExtensionView> extensions_;
    std::string_view source_;
    std::string_view member_;
    bool available_{};
};

inline constexpr std::string_view recordSelect = R"sql(
    SELECT r.ordinal, r.record_kind, r.source_id, r.source_type, r.type, r.conversion,
        coalesce(r.payload,p.payload), r.geometry, r.west, r.south, r.east, r.north,
        r.scale_minimum, r.scale_maximum, r.workspace, r.wkb_bytes, CASE WHEN r.wkb_bytes < 0 THEN p.geometry END,
        r.dataset_id
    FROM dataset_record r LEFT JOIN dataset_record p
        ON p.id=r.owner AND p.dataset_id=r.dataset_id AND p.ordinal=r.ordinal-1
    WHERE r.dataset_id = ?1
)sql";

ChartFeature readRecord(const Statement& row, const ExtensionView& extensions, StoredForms& forms,
                        bool attributes = true, bool geometry = true);
FeatureLink readLink(const Statement& row);

inline constexpr std::string_view linksSelect = R"sql(
    SELECT record_ordinal, ordinal, target_kind, target_layer, target_id, association, role
    FROM dataset_link WHERE dataset_id = ?1
)sql";

struct RecordLocator {
    LinkResolution resolution{LinkResolution::missing};
    sqlite3_int64 ordinal{};
    std::string sourceType;
};

class RecordLookup {
public:
    RecordLookup(sqlite3* db, const DatasetSnapshot& snapshot, StoredForms& forms)
        : extensions_(snapshot.extensions()), forms_(forms), datasetId_(snapshot.id()), key_(db, R"sql(
            SELECT ordinal, source_type FROM dataset_record
            WHERE dataset_id = ?1 AND record_kind = ?2 AND source_id = ?3 AND (?4 IS NULL OR source_type = ?4)
            LIMIT 2
          )sql", snapshot.statements()),
          record_(db, std::string(recordSelect) + " AND r.ordinal = ?2", snapshot.statements()),
          links_(db, std::string(linksSelect) + " AND record_ordinal = ?2 ORDER BY ordinal", snapshot.statements()) {}

    RecordLocator locate(RecordKind kind, std::string_view id, std::string_view type) const {
        key_.bind(1, datasetId_);
        key_.bind(2, static_cast<sqlite3_int64>(kind));
        key_.bindId(3, kind, id);
        if (!type.empty()) key_.bindSymbol(4, type);
        RecordLocator result;
        if (key_.row()) {
            result = {LinkResolution::resolved, key_.integer(0), key_.symbol(1)};
            if (key_.row()) result = {LinkResolution::ambiguous, 0, {}};
        }
        key_.reset();
        return result;
    }

    std::vector<FeatureLink> links(sqlite3_int64 ordinal) const {
        links_.bind(1, datasetId_);
        links_.bind(2, ordinal);
        std::vector<FeatureLink> result;
        while (links_.row()) {
            if (links_.integer(1) != static_cast<sqlite3_int64>(result.size())) invalidModel();
            result.push_back(readLink(links_));
        }
        links_.reset();
        return result;
    }

    ResolvedFeatureLink resolveLink(FeatureLink link) const {
        const auto found = locate(link.kind, link.targetId, link.targetLayer);
        std::optional<ChartRecordKey> target;
        if (found.resolution == LinkResolution::resolved) target = {link.kind, link.targetId, found.sourceType};
        return {std::move(link), found.resolution, std::move(target)};
    }

    std::vector<ResolvedFeatureLink> resolveLinks(sqlite3_int64 ordinal) const {
        auto outgoing = links(ordinal);
        std::vector<ResolvedFeatureLink> result;
        result.reserve(outgoing.size());
        for (auto& link : outgoing) result.push_back(resolveLink(std::move(link)));
        return result;
    }

    ChartFeature record(sqlite3_int64 ordinal, bool includeLinks = true, bool includeGeometry = true) const {
        record_.bind(1, datasetId_);
        record_.bind(2, ordinal);
        if (!record_.row()) invalidModel();
        FeatureVocabulary vocabulary;
        auto result = readRecord(record_, extensions_, forms_, true, includeGeometry);
        record_.reset();
        if (includeLinks) result.links = links(ordinal);
        return result;
    }

private:
    const ExtensionView& extensions_;
    StoredForms& forms_;
    sqlite3_int64 datasetId_;
    Statement key_;
    Statement record_;
    Statement links_;
};

// Local top K is sufficient for global top K. Limit concurrency to one
// task per physical file, and retry if publication straddled the reads.
template<class Query, class Less>
auto queryShards(const std::vector<std::unique_ptr<FeatureStore>>& shards,
                        std::size_t limit, Query query, Less less) {
    using Rows = decltype(query(*shards.front()));
    for (int attempt = 0; ; ++attempt) {
        const auto before = shards.front()->revision().inventory;
        std::vector<std::future<Rows>> jobs;
        for (const auto& shard : shards)
            jobs.push_back(std::async(std::launch::async, query, std::cref(*shard)));
        Rows result;
        for (auto& job : jobs) {
            auto rows = job.get();
            result.insert(result.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
        }
        if (before == shards.front()->revision().inventory) {
            std::stable_sort(result.begin(), result.end(), less);
            if (result.size() > limit) result.resize(limit);
            return result;
        }
        if (attempt == 2) throw std::runtime_error("Chart inventory changed during feature search");
    }
}

} // namespace chart::feature_store_detail
