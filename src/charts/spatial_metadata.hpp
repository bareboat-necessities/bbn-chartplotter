/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "charts/feature_store.hpp"
#include "core/coordinates.hpp"

class OGRGeometry;

namespace chart {

enum class MetadataCategory {
    soundingDatum, elevationDatum, clearanceDatum, horizontalCrs,
    depthUnits, elevationUnits, clearanceUnits, positionUnits,
    bathymetricQuality, dataAssessment, surveyQuality, nonBathymetricQuality, horizontalMeasurementQuality,
    verticalMeasurementQuality, horizontalAccuracy, verticalAccuracy, elevationAccuracy, clearanceAccuracy, verticalTechnique,
    surveyStart, surveyEnd, temporalVariation, validFrom, validUntil, seasonalFrom, seasonalUntil,
    seabedCompleteness, chartCoverage, sourceIdentifier, sourceDate, surveyAuthority, sourceHorizontalDatum,
    significantFeaturesDetected, sizeOfFeaturesDetected, leastDepthOfFeaturesMeasured
};

enum class MetadataMethod { explicitFeature, associatedRecord, geographicArea, datasetDefault, sourceConvention };

struct MetadataObservation {
    AttributeValue value;
    MetadataMethod method;
    std::string attribute;
    std::optional<ChartRecordKey> record;
    std::optional<std::size_t> ordinal;
    std::optional<FeatureQueryExtent> extent;
    // The encoded bounds of the observation's applicable depth layer.
    std::optional<double> minimumDepth;
    std::optional<double> maximumDepth;
    std::optional<AttributeValue> originalValue;
};

struct MetadataField {
    MetadataCategory category;
    // Equally applicable observations in deterministic source order.
    std::vector<MetadataObservation> observations;
    bool ambiguous{};
    bool incomplete{};

    [[nodiscard]] const AttributeValue* value() const;
    [[nodiscard]] bool usesDatasetDefault() const;
};

struct SpatialMetadata {
    DatasetVersionRef generation;
    std::vector<MetadataField> fields;
    bool incomplete{};
    bool resourcePressure{};

    [[nodiscard]] const MetadataField* find(MetadataCategory category) const;
    [[nodiscard]] const AttributeValue* value(MetadataCategory category) const;
};

struct SpatialMetadataRegion {
    std::size_t ordinal;
    ChartFeature record;
    FeatureQueryExtent extent;
};

struct MetadataQuery {
    const ChartFeature* feature{};
    std::span<const ChartFeature> associated{};
    // Encoded depth, in its source units, for an individual observation.
    // Without it, depth-restricted quality records are retained as conditional.
    std::optional<double> depth{};
    // Set for Sounding Z in a native S-101 record.
    bool soundingCoordinate{};
    // Match the geometry association of a selected point/curve when available.
    std::optional<ChartRecordKey> spatialRecord{};
};

[[nodiscard]] std::string_view metadataCategoryName(MetadataCategory category);
[[nodiscard]] std::string_view metadataMethodName(MetadataMethod method);
[[nodiscard]] std::size_t spatialMetadataBytes(const SpatialMetadata& metadata);

[[nodiscard]] const FeatureAttribute* chartAttribute(const ChartFeature& feature,
    std::initializer_list<std::string_view> names);
[[nodiscard]] std::optional<double> chartNumber(const FeatureAttribute* attribute);
[[nodiscard]] bool chartFeatureType(const ChartFeature& feature, std::initializer_list<std::string_view> names);
[[nodiscard]] std::optional<double> chartMetres(double value, std::string_view units);

struct SoundingMetadata {
    std::optional<AttributeValue> datum;
    std::optional<AttributeValue> units;
    bool incomplete{};
    bool ambiguous{};
};

// Bounded read snapshot for one generation and geographic window. A worker owns
// the resolver and its GEOS context. The caller holds the generation lease
// while constructing it. No SQLite I/O takes place after construction.
class SpatialMetadataResolver {
public:
    SpatialMetadataResolver(const FeatureStore& store, StoredDatasetMetadata dataset, FeatureQueryExtent extent,
        std::shared_ptr<ResourceManager> resources = {}, std::stop_token stop = {});
    ~SpatialMetadataResolver();
    SpatialMetadataResolver(const SpatialMetadataResolver&) = delete;
    SpatialMetadataResolver& operator=(const SpatialMetadataResolver&) = delete;

    [[nodiscard]] SpatialMetadata at(GeoPoint point, const ChartFeature* feature = nullptr,
        std::span<const ChartFeature> associated = {}) const;
    [[nodiscard]] SpatialMetadata at(GeoPoint point, MetadataQuery query) const;
    [[nodiscard]] SoundingMetadata soundingAt(GeoPoint point, MetadataQuery query = {}) const;
    [[nodiscard]] SpatialMetadata inRegions(std::span<const std::size_t> regions,
        const ChartFeature* feature = nullptr, std::span<const ChartFeature> associated = {}) const;
    [[nodiscard]] SpatialMetadata inRegions(std::span<const std::size_t> regions, MetadataQuery query) const;
    void batch(std::span<const GeoPoint> points,
        const std::function<void(std::size_t, const SpatialMetadata&)>& consume, MetadataQuery query = {},
        std::stop_token stop = {}) const;
    [[nodiscard]] const std::vector<SpatialMetadataRegion>& regions() const;
    [[nodiscard]] bool complete() const;
    // An admission failure occurred while loading or querying this working set.
    [[nodiscard]] bool resourcePressure() const;
    // Supply geometry clipped to the resolver window. The callback borrows
    // each exact WGS84 piece and its metadata only for the call.
    // A false return reports truncation, cancellation or unresolved geometry.
    [[nodiscard]] bool visitGeometry(const OGRGeometry& geometry,
        const std::function<void(const OGRGeometry&, const SpatialMetadata&)>& consume, MetadataQuery query = {},
        std::stop_token stop = {}) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
