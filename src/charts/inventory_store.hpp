/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/chart_inventory.hpp"
#include "charts/geographic_coverage.hpp"

#include <memory>
#include <unordered_set>

namespace chart {

enum class InventoryStatus { advertised, prepared, stale, unavailable, withdrawn };
enum class CoverageQuality { extent, providerPolygon, cellPolygon };

struct InventoryRevision {
    std::string identity;
    ChartInventoryCell cell;
    std::vector<CoveragePolygon> polygons;
    std::string producer;
    std::string issueDate;
    std::string statusDetail;
    std::string providerFingerprint;
    std::string standard;
    std::string horizontalCrs;
    std::string soundingDatum;
    std::string elevationDatum;
    std::string soundingUnits;
    std::string elevationUnits;
    std::uint64_t sourceBytes{};
    InventoryStatus status{InventoryStatus::advertised};
    CoverageQuality quality{CoverageQuality::extent};
    // Relative to the cache root. A legacy revision has no durable manifest.
    std::filesystem::path generationManifest;
    std::int64_t publication{};
};

class InventoryStore {
public:
    explicit InventoryStore(const std::filesystem::path& database);
    ~InventoryStore();

    [[nodiscard]] std::optional<InventoryRevision> active(std::string_view collection, std::string_view identity) const;
    [[nodiscard]] std::vector<InventoryRevision> candidates(std::string_view collection, Bounds view) const;

    // Swaps an entire provider catalogue as one transaction. A failed or
    // cancelled import leaves its previously published catalogue active.
    void replaceCatalogue(std::string_view collection, std::string_view fingerprint,
                         std::span<const InventoryRevision> records, std::stop_token stop = {});

    // Only a job that still sees the version it started with may publish.
    // An empty expected fingerprint means there was no active edition.
    [[nodiscard]] bool activate(std::string_view collection, const InventoryRevision& revision,
                                std::string_view expectedFingerprint, std::stop_token stop = {});
    [[nodiscard]] bool activateGeneration(const InventoryRevision& revision, std::int64_t expectedPublication,
                                          std::stop_token stop = {});
    // Called under the source archive lock after a complete import. Leaves
    // all heads untouched if any surviving member lacks its validated generation.
    [[nodiscard]] bool reconcileLocalArchive(const std::filesystem::path& source, std::string_view fingerprint,
                                             const std::unordered_set<std::string_view>& members, std::stop_token stop = {});
    // Active heads and their retained rollback revisions protect the bundle.
    [[nodiscard]] bool generationProtected(std::string_view fingerprint) const;
    [[nodiscard]] bool rollback(std::string_view collection, std::string_view identity,
                                std::string_view failedFingerprint);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
