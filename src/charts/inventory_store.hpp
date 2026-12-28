/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_inventory.hpp"
#include "charts/inventory_values.hpp"
#include "charts/geographic_coverage.hpp"
#include "enc/feature_model.hpp"

#include <functional>
#include <memory>
#include <unordered_set>
#include <variant>

namespace chart {

enum class InventoryStatus { advertised, prepared, stale, unavailable, withdrawn };
enum class CoverageQuality { extent, providerPolygon, cellPolygon };

enum class SourceAvailability { advertised, pending, downloading, local, missing, corrupt, failed };
enum class SourceFreshness {
    unchecked, current, updateAvailable, outdated, failed, cancelled, superseded, publisherCurrencyUnknown
};
enum class IngestionState { notStarted, queued, running, indexed, failed, cancelled };
enum class PortrayalState { notPrepared, queued, preparing, partial, prepared, failed, invalidated };
enum class ReliefState { notRequested, pending, partial, prepared, unsupportedDatum, missingSources, failed, invalidated };
enum class ActivationState { staged, validated, active, retired, failed, collectible };
enum class AccessState { unrestricted, restricted, authorizationRequired, authorized, expired, unavailable };

using LifecycleState = std::variant<SourceAvailability, SourceFreshness, IngestionState, PortrayalState,
                                    ReliefState, ActivationState, AccessState>;

[[nodiscard]] std::string_view lifecycleDimension(const LifecycleState& state);
[[nodiscard]] std::string_view lifecycleStateName(const LifecycleState& state);

struct InventoryGenerationKey {
    std::string collection;
    std::string identity;
    std::string fingerprint; // Empty for a transfer whose version is unknown.
};

struct InventoryObservation {
    LifecycleState state;
    std::string configuration{}; // Required for portrayal, optional for relief.
    std::string detail{};
    std::filesystem::path artifact{}; // Relative to the cache directory.
    std::uint64_t bytes{};
    std::int64_t retryAfter{}; // Unix seconds, or zero when no retry is scheduled.
    std::int64_t changed{}; // Unix seconds, assigned by the store.
};

struct InventoryRevision {
    std::string identity;
    ChartInventoryCell cell;
    std::vector<CoveragePolygon> polygons;
    InventoryProducer producer;
    std::string updateDate;
    std::string qualitySummary;
    std::string statusDetail;
    std::string providerFingerprint;
    InventoryProduct standard;
    InventoryValue<HorizontalCrs> horizontalCrs;
    std::string soundingDatum;
    std::string elevationDatum;
    InventoryValue<MeasurementUnit> soundingUnits;
    InventoryValue<MeasurementUnit> elevationUnits;
    std::uint64_t sourceBytes{};
    InventoryStatus status{InventoryStatus::advertised};
    CoverageQuality quality{CoverageQuality::extent};
    // Relative to the cache root. Empty for entries without a published generation.
    std::filesystem::path generationManifest;
    std::int64_t publication{};
    // Transient pack provenance, populated only when querying installed roots.
    std::vector<std::shared_ptr<const std::string>> packRegions{};
};

struct InventoryLifecycle {
    InventoryGenerationKey key;
    std::optional<InventoryRevision> revision;
    std::vector<InventoryObservation> observations;
    std::int64_t lastAccess{};
    bool withdrawn{};
};

struct InstalledChartGeneration {
    ChartProvider provider;
    std::string identity;
    std::filesystem::path manifest;
};

enum class InventoryCoverage { polygons, bounds, none };

class InventoryStore {
public:
    // Schema 5 names files inside the cache relative to it.
    static constexpr int schemaVersion = 5;
    explicit InventoryStore(const std::filesystem::path& database, bool readOnly = false);
    ~InventoryStore();

    [[nodiscard]] std::optional<InventoryRevision> active(std::string_view collection, std::string_view identity,
                                                          bool includeCoverage = true) const;
    [[nodiscard]] std::vector<InventoryRevision> candidates(std::string_view collection, Bounds view,
        std::optional<ChartProvider> provider = {},
        InventoryCoverage coverage = InventoryCoverage::polygons) const;
    [[nodiscard]] std::vector<InstalledChartGeneration> installedGenerations(
        std::stop_token stop = {}, bool* skippedObsoleteOsea = nullptr) const;

    // Swaps an entire provider catalogue as one transaction. A failed or
    // cancelled import leaves its previously published catalogue active.
    void replaceCatalogue(std::string_view collection, std::string_view fingerprint,
                         std::span<const InventoryRevision> records, std::stop_token stop = {},
                         bool retainWithdrawals = false);

    // Avoid materializing a complete provider revision vector on unchanged
    // refresh. The factory runs outside the mutex. Publication checks again
    // under BEGIN IMMEDIATE, including after concurrent refreshes.
    void refreshCatalogue(std::string_view collection, std::string_view fingerprint,
                          const std::function<std::vector<InventoryRevision>()>& build,
                          std::stop_token stop = {}, bool retainWithdrawals = false);

    // Only a job that still sees the version it started with may publish.
    // An empty expected fingerprint means there was no active edition.
    [[nodiscard]] bool activate(std::string_view collection, const InventoryRevision& revision,
                                std::string_view expectedFingerprint, std::stop_token stop = {});
    [[nodiscard]] bool activateGeneration(const InventoryRevision& revision, std::int64_t expectedPublication,
                                          std::stop_token stop = {}, const CoveragePartSource& coverage = {},
                                          std::span<const InventoryObservation> pending = {});
    // Borrowed inputs for a single atomic publication after the feature
    // transaction and all generation manifests are durable.
    struct Activation {
        const InventoryRevision& revision;
        std::int64_t expectedPublication;
        const CoveragePartSource& coverage;
        std::span<const InventoryObservation> pending;
    };
    [[nodiscard]] bool activateGroup(std::span<const Activation> group, std::stop_token stop = {});
    // Called under the source archive lock after a complete import. Leaves
    // all heads untouched if any surviving member lacks its validated generation.
    [[nodiscard]] bool reconcileLocalArchive(const std::filesystem::path& source, std::string_view fingerprint,
                                             const std::unordered_set<std::string_view>& members, std::stop_token stop = {});
    // Takes an installed chart out of use. Returns false if there is none.
    bool withdraw(std::string_view identity, std::string_view reason);
    // Active heads and their retained rollback revisions protect the bundle.
    [[nodiscard]] bool generationProtected(std::string_view fingerprint) const;
    [[nodiscard]] bool rollback(std::string_view collection, std::string_view identity,
                                std::string_view failedFingerprint);
    // Transient tasks hold the existing download or generation lease while
    // publishing observations. Active and retired status follow the head.
    void recordState(const InventoryGenerationKey& key, const InventoryObservation& observation);
    // A successfully decoded cached mesh can restore a configuration whose
    // last recorded build stopped before marking it prepared.
    void recordPreparedPortrayal(const InventoryGenerationKey& key, std::string_view configuration,
                                 const std::filesystem::path& artifact);
    void recordRelief(const DatasetVersionRef& version, const InventoryObservation& observation);
    [[nodiscard]] std::vector<InventoryLifecycle> lifecycle(std::string_view collection = {},
        std::string_view identity = {}, std::size_t limit = 100) const;
    // The caller must hold the exclusive artifact lease through collection.
    void forgetGenerationObservations(std::string_view fingerprint);

private:
    void recordState(const InventoryGenerationKey& key, const InventoryObservation& observation,
                     bool observedRelief);
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
