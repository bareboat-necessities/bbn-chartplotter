/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/spatial_metadata.hpp"
#include "charts/supporting_text.hpp"
#include "core/coordinates.hpp"
#include "scheduler/resource_manager.hpp"

namespace chart {

class DatasetGeneration;
class WorkerPool;

struct InspectionSounding {
    GeoPoint position;
    std::optional<double> encodedDepth;
    // Coordinate index within the stored record, when one unique observation
    // matches the displayed anchor and depth.
    std::optional<std::size_t> index;
};

struct InspectionSelection {
    std::shared_ptr<const DatasetGeneration> generation;
    std::size_t ordinal{};
    GeoPoint position;
    std::optional<InspectionSounding> sounding;
    std::stop_token stop;
    bool preview{}; // Resolve the feature label without geometry or document reads.
    std::string_view language{"eng"}; // Of the text in S-101 charts. Three letters.
};

struct InspectionCursor {
    std::vector<std::size_t> ancestry;
    std::size_t firstLink{};
};

struct InspectedAssociation {
    InspectionLink record;
    std::optional<InspectionCursor> children;
    bool cycle{};
    bool depthLimited{};
    std::optional<SupportingTextResult> supportingText;
};

// A record of contacts, service hours, notices or quality that an S-101 feature refers to.
struct InspectedInformation {
    ChartFeature record;
    std::optional<SupportingTextResult> supportingText;
};

enum class InspectionStatus { complete, partial, unavailable, deferred, cancelled, failed };
inline constexpr std::size_t inspectionTextLimit = 128 * 1024;

struct InspectionResult {
    std::uint64_t request{};
    InspectionSelection selection;
    std::optional<StoredDatasetMetadata> dataset;
    std::optional<InspectionRecord> record;
    std::optional<InspectionSounding> sounding;
    std::optional<SpatialMetadata> metadata;
    std::vector<std::vector<GeoPoint>> highlightPaths;
    std::optional<InspectionCursor> page;
    std::optional<InspectionCursor> next;
    std::vector<InspectedAssociation> associations;
    std::vector<InspectedInformation> information;
    std::optional<SupportingTextResult> supportingText;
    std::string presentation;
    InspectionStatus status{InspectionStatus::complete};
    bool datasetAttributesOmitted{};
    bool soundingUnresolved{};
    bool highlightLimited{};
    bool resourcePressure{};
    bool supportingTextOmitted{};
    std::string error;
    std::chrono::steady_clock::duration queuedFor{}, workTime{};
    ResourceReservation reservation;
    ResourceReservation presentationReservation;
};

// The host owns the WorkerPool and operates and destroys the inspector on its
// event thread. One scheduled job per inspector owns its SQLite session.
// Wake notifies the host of a result and may run on the host when submission
// fails. Describe and Report run on the worker before and after publication,
// respectively. Callbacks run without the state lock. They must return promptly
// and must not destroy the inspector or wait for its destruction. Destruction
// cancels pending work and waits for callbacks already in progress.
class FeatureInspector {
public:
    using Wake = std::function<void()>;
    using Report = std::function<void(const InspectionResult&)>;
    using Describe = std::function<std::string(const InspectionResult&)>;

    FeatureInspector(WorkerPool& workers, std::shared_ptr<ResourceManager> resources,
        Wake wake = {}, Report report = {}, Describe describe = {});
    ~FeatureInspector();
    FeatureInspector(const FeatureInspector&) = delete;
    FeatureInspector& operator=(const FeatureInspector&) = delete;

    [[nodiscard]] std::uint64_t select(InspectionSelection selection);
    [[nodiscard]] bool page(const InspectionResult& result, InspectionCursor cursor);
    [[nodiscard]] std::shared_ptr<const InspectionResult> take();
    void cancel();

private:
    struct State;
    WorkerPool& workers_;
    std::shared_ptr<State> state_;
    void schedule();
};

} // namespace chart
