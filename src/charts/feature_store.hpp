/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"
#include "charts/feature_shards.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

class ResourceManager;
class ResourceReservation;

struct FeatureQueryExtent {
    double west;
    double south;
    double east;
    double north;
};

struct FeatureSearch {
    std::string text;
    std::string type;
    // WGS 84 degrees. West greater than east crosses the antimeridian.
    std::optional<FeatureQueryExtent> extent;
    std::size_t limit{50};
};

struct FeatureSearchResult {
    std::string source;
    std::string member;
    std::string cell;
    std::string sourceId;
    std::string type;
    std::string sourceType;
    std::string name;
    std::optional<FeatureQueryExtent> extent;
    std::string fingerprint;
    double rank{};

    [[nodiscard]] DatasetVersionRef datasetVersion() const { return {source, member, fingerprint}; }
};

struct StoredFeature {
    FeatureSearchResult summary;
    // Feature attributes and original source attributes as JSON objects.
    std::string attributes;
    std::string sourceAttributes;
    std::vector<std::uint8_t> geometry;
    double scaleMinimum{};
    double scaleMaximum{};
};

struct NearbyFeature {
    FeatureSearchResult feature;
    double distanceNm;
};

// A normalized or source class to look for. With values, a record counts only
// if this attribute lists one of them.
struct FeatureKind {
    std::string type;
    std::string attribute{};
    std::vector<std::string> values{};
};

struct ObjectSearch {
    // Words in any order, each of which may be the start of a longer one.
    // Without words, named and unnamed objects match alike.
    std::string name;
    std::vector<FeatureKind> kinds; // Empty for every class.
    double longitude{}, latitude{}; // WGS 84 degrees. The nearest objects come first.
    std::optional<double> radiusMetres;
    std::size_t limit{50};
};

struct ObjectMatch {
    // A lower rank is a better match of the name. It goes before the distance.
    FeatureSearchResult feature;
    std::string otherName; // The name that matched, unless it is the main one.
    std::vector<FeatureAttribute> attributes;
    double distanceMetres{};             // To the nearest part, 0 inside an area.
    std::optional<double> bearing;       // True, towards that part. Empty at the object.
    double longitude{}, latitude{};      // On the object, close to its middle.
    unsigned compilationScale{};
    // The attributes keep the units of the chart. Empty if they are unknown.
    std::optional<double> clearanceMetres, depthMetres, heightMetres;
    // Origin assigned by a multi-store caller, retained when duplicates are merged.
    std::size_t storeIndex{};
};

// The same object on several charts, or in several parts, counts once. `more`
// tells whether the limit left anything out.
struct ObjectMatches {
    std::vector<ObjectMatch> list;
    bool more{};
};
[[nodiscard]] ObjectMatches uniqueObjects(ObjectMatches found, std::size_t limit);
// The nearest objects of several stores, as far as each of them has answered.
[[nodiscard]] ObjectMatches mergeObjects(std::span<const std::optional<ObjectMatches>> parts);

struct StoredDatasetMetadata {
    DatasetVersionRef version;
    DatasetMetadata metadata;
    std::optional<std::size_t> recordCount;
};

struct ChartRecordKey {
    RecordKind kind{RecordKind::feature};
    std::string sourceId;
    // May be empty when sourceId is unique within the record kind.
    std::string sourceType;

    bool operator==(const ChartRecordKey&) const = default;
};

enum class LinkResolution { resolved, missing, ambiguous };

// A record loaded without its unbounded outgoing association list.
struct InspectionRecord {
    ChartFeature feature;
    std::string name;
    bool attributesOmitted{};
    bool geometryOmitted{};
};

struct InspectionLink {
    FeatureLink link;
    LinkResolution resolution{LinkResolution::missing};
    std::optional<std::size_t> targetOrdinal;
    std::optional<InspectionRecord> target;
};

enum class InspectionLinkFilter { all, metadata };

struct StoredInspection {
    std::optional<StoredDatasetMetadata> dataset;
    std::optional<InspectionRecord> record;
    std::vector<InspectionLink> links;
    std::optional<std::size_t> nextLink;
    std::size_t bytesUsed{};
    bool datasetAttributesOmitted{};
    bool limited{};
};

struct ResolvedFeatureLink {
    FeatureLink link;
    LinkResolution resolution;
    std::optional<ChartRecordKey> target;
};

// An opaque keyset cursor tied to the originating connection and query scope.
struct SpatialQueryCursor {
    std::uint64_t connection{};
    std::int64_t databaseRevision{};
    std::int64_t inventoryRevision{};
    std::int64_t writes{};
    std::int64_t after{};
    std::uint64_t candidateScope{};
    std::uint64_t navigationScope{};
    unsigned shard{};
};

struct IndexedFeatureDetails {
    StoredDatasetMetadata dataset;
    ChartFeature record;
    std::vector<ResolvedFeatureLink> links;
};

struct IndexedFeature {
    FeatureSearchResult summary;
    std::span<const std::uint8_t> geometry;
    // Valid during the visitor call. Reads from the same SQLite snapshot.
    std::function<IndexedFeatureDetails()> details;
    // The attributes alone, without geometry and links.
    std::function<ChartFeature()> attributes;
};

struct SpatialCandidateScan {
    std::optional<SpatialQueryCursor> next;
    bool cancelled{};
    bool candidateLimit{};
    bool coverageCandidateLimit{};
    bool catalogueChanged{};
    bool cursorScopeMismatch{};
};

// A file-backed catalogue with indexed geographic and text queries, independent
// of loaded meshes, rendering state and portrayal filters. Thread-safe per handle.
class FeatureStore {
public:
    // Maintenance may delete retired rows but must never create or reset an index.
    enum class Mode { readOnly, readWrite, maintenance };
    enum class StageResult { written, retained };

    struct Options {
        // Target for the SQLite page cache per connection. Pages may spill to disk.
        std::size_t pageCacheKiB{2048};
        std::shared_ptr<ResourceManager> resources{};
        // Managed writers supply this at open so an existing binding can be
        // checked before even an obsolete, disposable index is replaced.
        std::filesystem::path inventory{};
        // Only enable for immutable, replayable chart spools. A cell that
        // exceeds the queue allowance is replayed via the streaming path.
        bool parallelEncoding{};
        // WAL pages between checkpoints, or 0 for a default that suits the
        // page cache.
        unsigned checkpointPages{};
        bool profile{};
        unsigned writerLimit{};
        unsigned shards{1};
        std::span<const FeatureRegion> regions{};
    };

    explicit FeatureStore(const std::filesystem::path& database, Mode mode = Mode::readWrite);
    FeatureStore(const std::filesystem::path& database, Mode mode, Options options);
    ~FeatureStore();

    // The caller supplies a stable source key and an optional member name for
    // exchange sets. Fingerprints identify complete source versions.
    [[nodiscard]] bool contains(std::string_view source, std::string_view member,
                                std::string_view fingerprint) const;
    [[nodiscard]] bool containsManaged(const DatasetVersionRef& version) const;
    // Mesh picks use one-based ordinals. A source fingerprint alone cannot
    // distinguish different ingestion orders for the same generation.
    [[nodiscard]] std::optional<std::uint64_t> managedRecordOrder(const DatasetVersionRef& version) const;
    // A bundle may be shared by multiple source identities or archive members.
    [[nodiscard]] std::vector<std::uint64_t> managedRecordOrders(std::string_view fingerprint) const;
    void replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                 const ChartDataset& dataset, std::stop_token stop = {});
    void removeOlderMembers(std::string_view source, std::string_view fingerprint);

    // A dedicated, initially empty writer can commit groups before their
    // inventory heads are published. Join all staging work inside the callback.
    // Independent work runs on the calling thread only when all rows
    // were copied and queued. Staging joins the writer before returning.
    using WhileQueued = std::function<void()>;
    using GroupWriter = std::function<void(const DatasetVersionRef&, const ChartRecordSource&,
                                           std::stop_token, const WhileQueued&)>;
    bool beginInitialImport();
    void stageGroup(const std::function<void(const GroupWriter&)>& prepare, std::stop_token stop = {});
    void endInitialImport();
    // While deferred, WAL commits are not synced and cells queued on the
    // writer may share a transaction, so unversioned readers on other
    // connections must not look up staged rows. Call commitDeferred, then sync
    // the file system before publishing any inventory head that refers to
    // them. Restoring commits and syncs the WAL for heads that retain rows.
    void deferCommitSync(bool deferred);
    // Commits cells that share a deferred transaction. Throws if a shared
    // commit failed since the last call, after those cells reported success.
    void commitDeferred();
    // While relaxed, every cell still commits by itself and is visible to
    // other connections at once, but its WAL commit is not synced. Call
    // syncCommits before publishing an inventory head that refers to it.
    // Each call with true needs one with false.
    void relaxCommitSync(bool relaxed);
    // Meanwhile a commit only checkpoints a very long WAL. checkpoint() does it
    // without blocking commits, once there are Options::checkpointPages.
    void checkpoint();
    // Syncs the WAL of every shard with commits that are not durable yet.
    void syncCommits();
    // The caller will publish a version staged earlier. An interrupted
    // process can have left its commit unsynced, so syncCommits covers it.
    void retainVersion(const DatasetVersionRef& version);

    // Staged rows are durable and addressable by version. Unversioned reads
    // see them only after the inventory publishes the corresponding revision.
    void bindInventory(const std::filesystem::path& inventory);
    void stage(const DatasetVersionRef& version, const ChartDataset& dataset, std::stop_token stop = {});
    // `written` preserves the supplied record order. `retained` keeps the order
    // of the existing version, including when an unmanaged version was adopted.
    StageResult stage(const DatasetVersionRef& version, const ChartRecordSource& source,
                      std::stop_token stop = {}, const WhileQueued& work = {});
    // Called by the cache collector holding the exclusive bundle lease and
    // the inventory snapshot lock. Returns true when no managed rows still
    // need the collection ledger, including any retained standalone datasets.
    bool collectRetired(std::string_view fingerprint);

    [[nodiscard]] std::vector<FeatureSearchResult> search(const FeatureSearch& query) const;
    [[nodiscard]] std::optional<StoredFeature> feature(std::string_view source, std::string_view member,
                                                       std::string_view sourceId) const;
    // Returns the complete ingested model in source record order.
    [[nodiscard]] std::optional<ChartDataset> dataset(std::string_view source, std::string_view member) const;
    [[nodiscard]] std::optional<StoredDatasetMetadata> metadata(std::string_view source,
                                                               std::string_view member) const;
    [[nodiscard]] std::optional<StoredDatasetMetadata> metadata(const DatasetVersionRef& version) const;
    // Managed source versions remain available after a new one is activated.
    [[nodiscard]] std::optional<ChartDataset> dataset(const DatasetVersionRef& version) const;
    // Replay complete versioned records in source order. Keep the generation pinned
    // across passes to prevent retirement between database snapshots.
    // An optional lower page limit still charges each independent replay connection.
    [[nodiscard]] std::optional<ChartRecordSource> records(const DatasetVersionRef& version,
                                                           std::stop_token stop = {},
                                                           std::size_t cacheLimitKiB = 0) const;
    [[nodiscard]] std::optional<ChartFeature> record(const DatasetVersionRef& version,
                                                     const ChartRecordKey& key) const;
    // Read one linked metadata record without its outgoing association list.
    // Preflight the decoded payload and geometry against a bounded workspace.
    [[nodiscard]] std::optional<ChartFeature> metadataRecord(const DatasetVersionRef& version,
        const ChartRecordKey& key, ResourceReservation& workspace, std::stop_token stop = {}) const;
    // Batch exact record lookups in one snapshot. Empty slots distinguish
    // missing or ambiguous targets without reordering the association list.
    [[nodiscard]] std::vector<std::optional<ChartFeature>> metadataRecords(const DatasetVersionRef& version,
        std::span<const ChartRecordKey> keys, ResourceReservation& workspace, std::stop_token stop = {}) const;
    // Zero-based normalized record order within this immutable source version.
    [[nodiscard]] std::optional<ChartFeature> recordAtOrdinal(const DatasetVersionRef& version,
                                                              std::size_t ordinal) const;
    [[nodiscard]] std::optional<std::vector<ResolvedFeatureLink>> resolveLinks(const DatasetVersionRef& version,
                                                                               const ChartRecordKey& key) const;
    [[nodiscard]] std::optional<std::vector<ResolvedFeatureLink>> resolveLinks(const DatasetVersionRef& version,
                                                                              std::size_t ordinal) const;
    // Read the origin, or one keyset page of outgoing links, within an exact
    // generation. The caller reserves byteBudget through the resource manager
    // and keeps the generation leased. Omitted payloads are reported explicitly.
    [[nodiscard]] std::optional<StoredInspection> inspect(const DatasetVersionRef& version,
        std::size_t ordinal, std::optional<std::size_t> firstLink, std::size_t byteBudget,
        std::stop_token stop = {}, InspectionLinkFilter filter = InspectionLinkFilter::all,
        bool includeGeometry = true) const;
    // Intersect actual WGS 84 feature geometry after the R*Tree extent filter.
    // The limit applies to the direct matches. Include their transitive links
    // within this dataset, preserving source order and unresolved links.
    [[nodiscard]] std::optional<ChartDataset> subset(const DatasetVersionRef& version, FeatureQueryExtent extent,
                                                     std::size_t limit = 50, std::stop_token stop = {}) const;
    // Stream the direct intersections of one immutable generation in source order.
    // Empty types selects every feature class. It matches either normalized or
    // source classes. Records and their outgoing link identifiers are borrowed
    // during the visitor call. Hold the generation lease and do not reenter
    // this connection during the scan. Returns false when no complete model
    // exists or an indexed candidate has unreadable geometry.
    bool visitVersionSpatialRecords(const DatasetVersionRef& version, FeatureQueryExtent extent,
        std::span<const std::string_view> types,
        const std::function<void(std::size_t, const ChartFeature&)>& visitor, std::stop_token stop = {}) const;
    // Proposal-only bounding-box scan of classes in an unwrapped window, by
    // normalized name or by that of the source. Skips associations. A false
    // return discards the entire proposal. Several workers read the shards at
    // the same time and call the visitor concurrently. A filter can leave out
    // records by store and row before they are read.
    using RecordFilter = std::function<bool(const FeatureStore&, std::int64_t row)>;
    bool visitPlanningFeatures(FeatureQueryExtent extent, std::span<const std::string_view> types,
        std::size_t limit, const std::function<bool(const StoredDatasetMetadata&, const ChartFeature&)>& visitor,
        std::stop_token stop, unsigned workers = 1, const RecordFilter& wanted = {}) const;
    // Sorts by distance to chart geometry in a local azimuthal equidistant
    // projection. The radius is nautical miles and input is WGS 84 degrees.
    [[nodiscard]] std::vector<NearbyFeature> nearby(double lon, double lat, double radiusNm,
                                                    std::string_view type = {}, std::size_t limit = 50) const;

    // Finds objects by name and class for a person, best match and nearest
    // first. Throws once `stop` is requested.
    [[nodiscard]] ObjectMatches objects(const ObjectSearch& query, std::stop_token stop = {}) const;

    // Comparable only on this store. Includes externally published inventory
    // changes and writes made on this connection.
    struct Revision {
        std::int64_t data, inventory, writes;
        bool operator==(const Revision&) const = default;
    };
    [[nodiscard]] Revision revision() const;

    // Scan coverage records and candidates within a single read snapshot. A
    // visitor returns false to leave its current candidate for the next page.
    // Reuse a cursor only for the same extent and feature class. If the scope
    // or catalogue changed, restart with an empty cursor.
    // Boxes within the extent, if any, replace it in the index scan: a long
    // narrow corridor touches few of the features in its bounding box.
    // Visitors must not reenter this FeatureStore connection.
    [[nodiscard]] SpatialCandidateScan visitSpatialCandidates(FeatureQueryExtent extent,
        std::string_view type, const std::optional<SpatialQueryCursor>& cursor, std::size_t candidateLimit,
        const std::function<void(const IndexedFeature&)>& coverageVisitor,
        const std::function<bool(const IndexedFeature&)>& visitor, std::stop_token stop = {},
        std::span<const FeatureQueryExtent> boxes = {}) const;

private:
    // A new database takes schema `created`, or the current one for zero.
    FeatureStore(const std::filesystem::path& database, Mode mode, Options options, std::int64_t created);
    StageResult write(const DatasetVersionRef& version, const ChartRecordSource& records, bool managed,
                      std::stop_token stop, bool grouped = false, const WhileQueued& work = {});
    void deferCommitSync(bool deferred, int writers);
    struct Impl;
    std::unique_ptr<Impl> impl_;
    std::vector<std::unique_ptr<FeatureStore>> shards_;
    FeatureStore& route(std::string_view source, std::string_view member, bool writing = false) const;
};

} // namespace chart
