/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/spatial_metadata.hpp"
#include "charts/spatial_partition.hpp"
#include "scheduler/resource_manager.hpp"

#include <ogr_geometry.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <exception>
#include <numeric>
#include <stdexcept>
#include <type_traits>

namespace chart {
namespace {

using enum MetadataCategory;
using enum MetadataMethod;

constexpr std::array regionTypes{
    std::string_view{"M_SDAT"}, std::string_view{"SoundingDatum"}, std::string_view{"M_VDAT"},
    std::string_view{"VerticalDatumOfData"}, std::string_view{"VerticalDatum"}, std::string_view{"M_QUAL"},
    std::string_view{"QualityOfBathymetricData"}, std::string_view{"M_ACCY"},
    std::string_view{"QualityOfNonBathymetricData"}, std::string_view{"M_SREL"}, std::string_view{"QualityOfSurvey"},
    std::string_view{"M_COVR"}, std::string_view{"DataCoverage"}, std::string_view{"M_HOPA"},
    std::string_view{"UNSARE"}, std::string_view{"UnsurveyedArea"}
};

constexpr std::size_t maximumRegions = 4096;
constexpr std::size_t maximumCacheBytes = 24U << 20;

std::size_t stringStorage(const std::string& value) {
    // Include storage outside the string object and allocator overhead.
    return value.empty() ? 0 : value.size() + 32;
}

std::size_t attributeStorage(const AttributeValue& value) {
    return std::visit([](const auto& item) -> std::size_t {
        using Type = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<Type, std::string>) {
            return stringStorage(item);
        } else if constexpr (std::is_same_v<Type, std::vector<std::string>>) {
            auto bytes = item.size() * sizeof(std::string);
            for (const auto& text : item) bytes += stringStorage(text);
            return bytes;
        } else if constexpr (std::is_same_v<Type, std::vector<std::int64_t>> ||
                             std::is_same_v<Type, std::vector<double>>) {
            return item.size() * sizeof(typename Type::value_type);
        }
        return 0;
    }, value);
}

std::size_t regionStorage(const ChartFeature& record) {
    auto bytes = 2 * sizeof(SpatialMetadataRegion) + record.geometry.size() +
        stringStorage(record.sourceId) + stringStorage(record.sourceType) + stringStorage(record.type) +
        stringStorage(record.conversion) + record.links.size() * sizeof(FeatureLink);
    for (const auto* attributes : {&record.attributes, &record.sourceAttributes}) {
        bytes += attributes->size() * sizeof(FeatureAttribute);
        for (const auto& attribute : *attributes) {
            bytes += stringStorage(attribute.code) + attributeStorage(attribute.value);
        }
    }
    for (const auto& link : record.links) {
        bytes += stringStorage(link.targetLayer) + stringStorage(link.targetId) +
            stringStorage(link.association) + stringStorage(link.role);
    }
    return bytes;
}

bool present(const AttributeValue& value) {
    if (std::holds_alternative<std::monostate>(value)) return false;
    if (const auto* text = std::get_if<std::string>(&value)) return !text->empty();
    return true;
}

bool validDatum(const AttributeValue& value) {
    if (!present(value)) return false;
    const auto text = attributeText(value);
    return text != "0" && text != "unknown" && text != "Unknown";
}

bool datumCategory(MetadataCategory category) {
    return category == soundingDatum || category == elevationDatum || category == clearanceDatum;
}

bool sameValue(const AttributeValue& first, const AttributeValue& second) {
    if (!present(first) || !present(second)) return !present(first) && !present(second);
    return first == second || attributeText(first) == attributeText(second);
}

[[nodiscard]] bool depthFeature(const ChartFeature& feature) {
    return chartFeatureType(feature, {"SOUNDG", "Sounding", "DEPARE", "DepthArea", "DRGARE", "DredgedArea",
        "DEPCNT", "DepthContour", "SBDARE", "SeabedArea", "WRECKS", "Wreck", "UWTROC", "UnderwaterAwashRock",
        "OBSTRN", "Obstruction", "SWPARE", "HighConfidenceDepthArea", "SweptArea", "UNSARE", "UnsurveyedArea",
        "M_QUAL", "QualityOfBathymetricData", "M_SREL", "QualityOfSurvey"}) ||
        chartAttribute(feature, {"VALSOU", "DRVAL1", "DRVAL2", "VALDCO", "valueOfSounding",
            "depthRangeMinimumValue", "depthRangeMaximumValue", "valueOfDepthContour"});
}

constexpr bool usableSpatialLink(const ChartFeature& record, const MetadataQuery& query) {
    if (record.kind != RecordKind::spatial || !query.spatialRecord) return true;
    return record.sourceId == query.spatialRecord->sourceId &&
        record.sourceType == query.spatialRecord->sourceType;
}

ChartRecordKey keyOf(const ChartFeature& record) {
    return {record.kind, record.sourceId, record.sourceType};
}

std::optional<double> minimumForQuality(const ChartFeature& record) {
    // S-57 DRVAL1 reports swept clearance, not the start of a quality layer.
    if (chartFeatureType(record, {"M_QUAL"})) return {};
    return chartNumber(chartAttribute(record, {"depthRangeMinimumValue"}));
}

std::optional<double> maximumForQuality(const ChartFeature& record) {
    return chartNumber(chartAttribute(record, {"DRVAL2", "depthRangeMaximumValue"}));
}

FeatureQueryExtent fullPrecisionBounds(const ChartFeature& record) {
    const auto& bounds = *record.bounds;
    return {bounds.minX, bounds.minY, bounds.maxX, bounds.maxY};
}

double normalLongitude(double value) {
    return std::remainder(value, 360.0);
}

FeatureQueryExtent includeSeam(FeatureQueryExtent extent) {
    // The two numeric representations of the antimeridian are one physical
    // meridian. Include both ends in a degenerate query or a touching window.
    if (extent.west <= extent.east && (extent.west > -180 || extent.east < 180)) {
        if (extent.west == -180) extent.west = 180;
        if (extent.east == 180) extent.east = -180;
    }
    return extent;
}

bool within(GeoPoint point, FeatureQueryExtent area) {
    const auto contains = [&](double longitude) {
        if (area.west <= area.east) return longitude >= area.west && longitude <= area.east;
        return longitude >= area.west || longitude <= area.east;
    };
    return point.latitude >= area.south && point.latitude <= area.north &&
        (contains(point.longitude) || (std::abs(point.longitude) == 180 && contains(-point.longitude)));
}

struct LookupSource {
    MetadataMethod method;
    const ChartFeature* record{};
    const SpatialMetadataRegion* region{};
    std::optional<double> minimumDepth;
    std::optional<double> maximumDepth;
};

class Resolution {
public:
    Resolution(const StoredDatasetMetadata& dataset, MetadataQuery query, bool incomplete, bool pressure,
        bool datumOnly)
        : result_{dataset.version, {}, incomplete, pressure}, query_(query), datumOnly_(datumOnly),
          inland_(isInlandEnc(dataset.metadata)) {}

    void add(MetadataCategory category, const LookupSource& source, std::string_view code, AttributeValue value,
             std::optional<AttributeValue> original = {}) {
        if (datumOnly_ && category != soundingDatum && category != depthUnits) return;
        const auto rank = [](MetadataMethod method) { return static_cast<int>(method); };
        const auto found = std::ranges::find(result_.fields, category, &MetadataField::category);
        auto& field = found == result_.fields.end() ? result_.fields.emplace_back(MetadataField{category, {}}) : *found;
        if (!field.observations.empty()) {
            const auto previous = rank(field.observations.front().method);
            if (previous < rank(source.method)) return;
            if (previous > rank(source.method)) field.observations.clear();
        }
        MetadataObservation observation{
            std::move(value), source.method, std::string(code),
            source.record ? std::optional{keyOf(*source.record)} : std::nullopt,
            source.region ? std::optional{source.region->ordinal} : std::nullopt,
            source.region ? std::optional{source.region->extent} : std::nullopt,
            source.minimumDepth, source.maximumDepth, std::move(original)
        };
        field.observations.push_back(std::move(observation));
    }

    void read(MetadataCategory category, const LookupSource& source, std::initializer_list<std::string_view> names,
        bool required = false) {
        if (datumOnly_ && category != soundingDatum && category != depthUnits) return;
        if (const auto* attribute = chartAttribute(*source.record, names)) {
            add(category, source, attribute->code, attribute->value);
        } else if (required) {
            add(category, source, *names.begin(), {});
        }
    }

    void readPrefix(MetadataCategory category, const LookupSource& source, std::string_view prefix) {
        if (datumOnly_) return;
        // GDAL can flatten repeated complex fields with a trailing occurrence index.
        const auto& attributes = source.record->attributes.empty() ? source.record->sourceAttributes
                                                                  : source.record->attributes;
        for (const auto& field : attributes) {
            if (field.code.starts_with(prefix) && present(field.value)) add(category, source, field.code, field.value);
        }
    }

    void feature(const ChartFeature& record, bool native) {
        const LookupSource explicitRecord{explicitFeature, &record, nullptr, {}, {}};
        if (native && (query_.soundingCoordinate || chartFeatureType(record, {"Sounding"}))) {
            read(soundingDatum, explicitRecord, {"sourceVerticalCrs"}, true);
        }
        const bool height = chartAttribute(record, {"ELEVAT", "HEIGHT", "elevation", "height"});
        const bool clearance = chartAttribute(record, {"VERCLR", "VERCCL", "VERCOP", "VERCSA",
            "verticalClearanceFixed.verticalClearanceValue", "verticalClearanceOpen.verticalClearanceValue",
            "verticalClearanceClosed.verticalClearanceValue", "verticalClearanceSafe.verticalClearanceValue"});
        if (height) read(elevationDatum, explicitRecord, {"VERDAT", "datumDifferenceInformation.verticalDatum", "verticalDatum"});
        if (clearance) read(clearanceDatum, explicitRecord, {"VERDAT", "datumDifferenceInformation.verticalDatum", "verticalDatum"});
        commonQuality(explicitRecord);
        if (height) read(elevationAccuracy, explicitRecord, {"VERACC", "verticalUncertainty.uncertaintyFixed"});
        if (clearance) read(clearanceAccuracy, explicitRecord, {"VERACC",
            "verticalClearanceFixed.verticalUncertainty.uncertaintyFixed",
            "verticalClearanceOpen.verticalUncertainty.uncertaintyFixed",
            "verticalClearanceClosed.verticalUncertainty.uncertaintyFixed",
            "verticalClearanceSafe.verticalUncertainty.uncertaintyFixed"});
        read(sourceIdentifier, explicitRecord, {"SORIND", "sourceIndication.source"});
        read(sourceDate, explicitRecord, {"SORDAT", "sourceIndication.reportedDate"});
        read(validFrom, explicitRecord, {"DATSTA", "fixedDateRange.dateStart"});
        read(validUntil, explicitRecord, {"DATEND", "fixedDateRange.dateEnd"});
        read(seasonalFrom, explicitRecord, {"PERSTA", "periodicDateRange.dateStart"});
        read(seasonalUntil, explicitRecord, {"PEREND", "periodicDateRange.dateEnd"});
    }

    void association(const ChartFeature& record) {
        if (!usableSpatialLink(record, query_)) return;
        const LookupSource associated{associatedRecord, &record, nullptr, {}, {}};
        if (record.kind == RecordKind::spatial || chartFeatureType(record, {"SpatialQuality"})) {
            commonQuality(associated);
        }
        if (chartFeatureType(record, {"QualityOfSurvey"})) {
            survey(associated);
        }
    }

    void area(const SpatialMetadataRegion& region) {
        const auto& record = region.record;
        LookupSource area{geographicArea, &record, &region, {}, {}};
        if (chartFeatureType(record, {"M_SDAT", "SoundingDatum"})) {
            read(soundingDatum, area, {"VERDAT", "verticalDatum"}, true);
        } else if (chartFeatureType(record, {"M_VDAT", "VerticalDatumOfData", "VerticalDatum"})) {
            read(elevationDatum, area, {"VERDAT", "verticalDatum"}, true);
            if (!inland_) read(clearanceDatum, area, {"VERDAT", "verticalDatum"}, true);
        } else if (!datumOnly_) {
            geographicQuality(area);
        }
    }

    void defaults(const DatasetMetadata& dataset) {
        constexpr LookupSource defaults{datasetDefault, nullptr, nullptr, {}, {}};
        constexpr LookupSource conventions{sourceConvention, nullptr, nullptr, {}, {}};
        if (dataset.standard == EncStandard::openSeaMap) {
            if (!dataset.horizontalCrs.empty()) {
                add(horizontalCrs, conventions, "OpenStreetMap horizontal reference", dataset.horizontalCrs);
            }
            add(clearanceUnits, conventions, "OpenSeaMap normalized clearance unit", std::string{"m"});
            return;
        }
        const bool s57 = dataset.standard == EncStandard::s57;
        const auto encoded = [&](MetadataCategory category, std::string_view code, const std::string& value) {
            const auto* raw = featureAttribute(dataset.sourceAttributes, code);
            if (!value.empty()) add(category, defaults, code, value, raw ? std::optional{*raw} : std::nullopt);
        };
        if (s57) {
            encoded(soundingDatum, "DSPM_SDAT", dataset.depthDatum);
            encoded(elevationDatum, "DSPM_VDAT", dataset.elevationDatum);
            // Inland elevation references do not establish bridge-clearance reference levels.
            if (!inland_) encoded(clearanceDatum, "DSPM_VDAT", dataset.elevationDatum);
            if (const auto* hdat = featureAttribute(dataset.sourceAttributes, "DSPM_HDAT")) {
                add(horizontalCrs, defaults, "DSPM_HDAT",
                    attributeText(*hdat) == "2" ? AttributeValue{std::string{"EPSG:4326"}} : AttributeValue{}, *hdat);
            } else if (!dataset.horizontalCrs.empty()) {
                add(horizontalCrs, conventions, "ENC horizontal reference", dataset.horizontalCrs);
            }
        } else if (!dataset.horizontalCrs.empty()) {
            add(horizontalCrs, conventions, "ENC horizontal reference", dataset.horizontalCrs);
        }
        const auto units = [&](MetadataCategory category, std::string_view code, const std::string& legacy,
                               std::string_view feetCode) {
            if (!s57) {
                add(category, conventions, "S-101 metric unit", std::string{"m"});
                return;
            }
            const auto* raw = featureAttribute(dataset.sourceAttributes, code);
            if (!raw) {
                encoded(category, code, legacy);
                return;
            }
            const auto text = attributeText(*raw);
            const auto unit = text == "1" ? "m" : !feetCode.empty() && text == feetCode ? "ft" : "";
            add(category, defaults, code, std::string{unit}, *raw);
        };
        units(depthUnits, "DSPM_DUNI", dataset.depthUnits, "3");
        units(elevationUnits, "DSPM_HUNI", dataset.elevationUnits, "2");
        units(clearanceUnits, "DSPM_HUNI", dataset.elevationUnits, "2");
        units(positionUnits, "DSPM_PUNI", {}, {});
    }

    SpatialMetadata finish() && {
        for (auto& field : result_.fields) {
            if (field.category == chartCoverage) {
                // An ENC no-coverage polygon excludes an area even when a
                // positive footprint also surrounds it. Keep both records.
                const auto exclusion = std::ranges::find_if(field.observations, [](const auto& observation) {
                    return attributeText(observation.value) == "2";
                });
                if (exclusion != field.observations.end()) {
                    std::rotate(field.observations.begin(), exclusion, exclusion + 1);
                    continue;
                }
            }
            const auto& first = field.observations.front();
            field.ambiguous = std::ranges::any_of(field.observations, [&](const auto& observation) {
                if (!sameValue(first.value, observation.value)) return true;
                // A local datum code denotes no common physical surface
                // across distinct source observations.
                return datumCategory(field.category) && attributeText(first.value) == "24" &&
                    first.ordinal != observation.ordinal;
            });
            field.incomplete = field.ambiguous || !present(first.value) ||
                (datumCategory(field.category) && !validDatum(first.value)) ||
                (!query_.depth && std::ranges::any_of(field.observations, [](const auto& observation) {
                    return observation.minimumDepth || observation.maximumDepth;
                }));
            result_.incomplete |= field.incomplete;
        }
        return std::move(result_);
    }

private:
    void commonQuality(const LookupSource& source) {
        read(horizontalMeasurementQuality, source, {"QUAPOS", "qualityOfHorizontalMeasurement"});
        read(verticalMeasurementQuality, source, {"QUASOU", "qualityOfVerticalMeasurement"});
        read(horizontalAccuracy, source, {"POSACC", "horizontalPositionUncertainty",
            "horizontalPositionUncertainty.uncertaintyFixed",
            "spatialAccuracy.horizontalPositionUncertainty.uncertaintyFixed"});
        read(verticalAccuracy, source, {"SOUACC", "verticalUncertainty", "verticalUncertainty.uncertaintyFixed",
            "spatialAccuracy.verticalUncertainty.uncertaintyFixed"});
        read(verticalTechnique, source, {"TECSOU", "techniqueOfVerticalMeasurement"});
    }

    void survey(const LookupSource& source) {
        commonQuality(source);
        read(surveyQuality, source, {"SURTYP", "surveyType", "categoryOfSurvey"});
        read(surveyStart, source, {"SURSTA", "surveyDateRange.dateStart"});
        read(surveyEnd, source, {"SUREND", "surveyDateRange.dateEnd"});
        read(surveyAuthority, source, {"SURATH", "surveyAuthority"});
        read(seabedCompleteness, source, {"fullSeafloorCoverageAchieved"});
    }

    void geographicQuality(LookupSource area) {
        const auto& record = *area.record;
        const bool bathymetry = !query_.feature || depthFeature(*query_.feature);
        if (chartFeatureType(record, {"M_QUAL", "QualityOfBathymetricData"}) && bathymetry) {
            area.minimumDepth = minimumForQuality(record);
            area.maximumDepth = maximumForQuality(record);
            if (query_.depth && ((area.minimumDepth && *query_.depth < *area.minimumDepth) ||
                                 (area.maximumDepth && *query_.depth > *area.maximumDepth))) return;
            read(bathymetricQuality, area, {"CATZOC", "categoryOfZoneOfConfidenceInData"});
            readPrefix(bathymetricQuality, area, "zoneOfConfidence.categoryOfZoneOfConfidenceInData");
            read(dataAssessment, area, {"dataAssessment"});
            read(significantFeaturesDetected, area, {"featuresDetected.significantFeaturesDetected"});
            read(sizeOfFeaturesDetected, area, {"featuresDetected.sizeOfFeaturesDetected"});
            read(leastDepthOfFeaturesMeasured, area, {"featuresDetected.leastDepthOfDetectedFeaturesMeasured"});
            // M_QUAL quality with a swept depth applies to the sweep, not the
            // underlying seabed depth. Keep the raw metadata area available.
            if (!chartAttribute(record, {"DRVAL1"})) commonQuality(area);
            read(surveyStart, area, {"SURSTA", "surveyDateRange.dateStart"});
            read(surveyEnd, area, {"SUREND", "surveyDateRange.dateEnd"});
            read(temporalVariation, area, {"categoryOfTemporalVariation"});
            read(seabedCompleteness, area, {"fullSeafloorCoverageAchieved"});
        } else if (chartFeatureType(record, {"M_SREL", "QualityOfSurvey"}) && bathymetry) {
            survey(area);
        } else if (chartFeatureType(record, {"M_ACCY", "QualityOfNonBathymetricData"}) &&
                   (!query_.feature || !bathymetry)) {
            read(nonBathymetricQuality, area, {"dataAssessment"});
            read(temporalVariation, area, {"categoryOfTemporalVariation"});
            commonQuality(area);
        } else if (chartFeatureType(record, {"M_COVR", "DataCoverage"})) {
            if (chartFeatureType(record, {"DataCoverage"}) && !chartFeatureType(record, {"M_COVR"})) {
                add(chartCoverage, area, "DataCoverage", std::int64_t{1});
            } else {
                read(chartCoverage, area, {"CATCOV"}, true);
            }
        } else if (chartFeatureType(record, {"M_HOPA"})) {
            read(sourceHorizontalDatum, area, {"HORDAT"});
        } else if (chartFeatureType(record, {"UNSARE", "UnsurveyedArea"}) && bathymetry) {
            add(seabedCompleteness, area, "UnsurveyedArea", false);
        }
    }

    SpatialMetadata result_;
    MetadataQuery query_;
    bool datumOnly_;
    bool inland_;
};

} // namespace

namespace {

constexpr auto metadataNames = std::to_array<std::string_view>({
    "sounding-datum", "elevation-datum", "clearance-datum", "horizontal-crs",
    "depth-units", "elevation-units", "clearance-units", "position-units",
    "bathymetric-quality", "data-assessment", "survey-quality", "non-bathymetric-quality",
    "horizontal-measurement-quality", "vertical-measurement-quality", "horizontal-accuracy",
    "vertical-accuracy", "elevation-accuracy", "clearance-accuracy", "vertical-technique",
    "survey-start", "survey-end", "temporal-variation", "valid-from", "valid-until", "seasonal-from", "seasonal-until",
    "seabed-completeness", "chart-coverage", "source-identifier", "source-date", "survey-authority",
    "source-horizontal-datum", "significant-features-detected", "size-of-features-detected", "least-depth-of-features-measured"
});
static_assert(metadataNames.size() == static_cast<std::size_t>(MetadataCategory::leastDepthOfFeaturesMeasured) + 1);
constexpr auto metadataMethods = std::to_array<std::string_view>({
    "feature", "association", "geographic", "dataset-default", "source-convention"
});

std::size_t valueBytes(const AttributeValue& attribute) {
    return std::visit([]<class T>(const T& value) -> std::size_t {
        if constexpr (std::is_same_v<T, std::vector<std::string>>) {
            auto bytes = value.capacity() * sizeof(std::string);
            for (const auto& text : value) bytes += text.capacity() + 1;
            return bytes;
        } else if constexpr (requires { value.capacity(); }) {
            return (value.capacity() + 1) * sizeof(typename T::value_type);
        }
        return 0;
    }, attribute);
}

} // namespace

std::string_view metadataCategoryName(MetadataCategory category) {
    return metadataNames.at(static_cast<std::size_t>(category));
}

std::string_view metadataMethodName(MetadataMethod method) {
    return metadataMethods.at(static_cast<std::size_t>(method));
}

std::size_t spatialMetadataBytes(const SpatialMetadata& metadata) {
    auto bytes = sizeof(metadata) + metadata.generation.source.capacity() + metadata.generation.member.capacity() +
        metadata.generation.fingerprint.capacity() + metadata.fields.capacity() * sizeof(MetadataField);
    for (const auto& field : metadata.fields) {
        bytes += field.observations.capacity() * sizeof(MetadataObservation);
        for (const auto& observation : field.observations) {
            bytes += observation.attribute.capacity() + valueBytes(observation.value);
            if (observation.originalValue) bytes += valueBytes(*observation.originalValue);
            if (observation.record) bytes += observation.record->sourceId.capacity() + observation.record->sourceType.capacity();
        }
    }
    return bytes;
}

const FeatureAttribute* chartAttribute(const ChartFeature& feature, std::initializer_list<std::string_view> names) {
    for (const auto name : names) {
        for (const auto* attributes : {&feature.sourceAttributes, &feature.attributes}) {
            const auto found = std::ranges::find(*attributes, name, &FeatureAttribute::code);
            if (found != attributes->end() && present(found->value)) return &*found;
        }
    }
    return nullptr;
}

std::optional<double> chartNumber(const FeatureAttribute* attribute) {
    if (!attribute) return {};
    if (const auto* value = std::get_if<double>(&attribute->value); value && std::isfinite(*value)) return *value;
    if (const auto* value = std::get_if<std::int64_t>(&attribute->value)) return static_cast<double>(*value);
    if (const auto* text = std::get_if<std::string>(&attribute->value)) {
        double value{};
        const auto parsed = std::from_chars(text->data(), text->data() + text->size(), value);
        if (parsed.ec == std::errc{} && parsed.ptr == text->data() + text->size() && std::isfinite(value)) return value;
    }
    return {};
}

bool chartFeatureType(const ChartFeature& feature, std::initializer_list<std::string_view> names) {
    return std::ranges::any_of(names, [&](const auto name) { return feature.sourceType == name || feature.type == name; });
}

std::optional<double> chartMetres(double value, std::string_view units) {
    if (!std::isfinite(value)) return {};
    if (units == "m") return value;
    if (units == "ft") return value * 0.3048;
    if (units == "fathom") return value * 1.8288;
    return {};
}

const AttributeValue* MetadataField::value() const {
    if (incomplete || observations.empty()) return nullptr;
    return &observations.front().value;
}

bool MetadataField::usesDatasetDefault() const {
    return value() && observations.front().method == datasetDefault;
}

const MetadataField* SpatialMetadata::find(MetadataCategory category) const {
    const auto found = std::ranges::find(fields, category, &MetadataField::category);
    return found == fields.end() ? nullptr : &*found;
}

const AttributeValue* SpatialMetadata::value(MetadataCategory category) const {
    const auto* field = find(category);
    return field ? field->value() : nullptr;
}

struct SpatialMetadataResolver::Impl {
    Impl(const FeatureStore& store, StoredDatasetMetadata source, FeatureQueryExtent area,
        std::shared_ptr<ResourceManager> manager, std::stop_token stop)
        : dataset(std::move(source)), extent(area), resources(std::move(manager)) {
        if (resources) {
            auto reserved = resources->tryReserve(ResourceKind::query, 4096);
            if (!reserved) {
                pressure = true;
                return;
            }
            reservation = std::move(*reserved);
        }
        if (!dataset.recordCount || stop.stop_requested()) return;
        try {
            const auto longitude = std::midpoint(area.west, area.west <= area.east ? area.east : area.east + 360);
            partition = std::make_unique<SpatialPartition>(longitude, resources);
            loaded = store.visitVersionSpatialRecords(dataset.version, includeSeam(extent), regionTypes,
                [&](std::size_t ordinal, const ChartFeature& record) {
                    ResourceReservation parsing;
                    if (resources) {
                        auto charge = resources->tryReserve(ResourceKind::query, 1024 + record.geometry.size() * 16);
                        if (!charge) throw ResourcePressure("Chart metadata geometry working memory");
                        parsing = std::move(*charge);
                    }
                    OGRGeometry* raw{};
                    const auto decoded = OGRGeometryFactory::createFromWkb(record.geometry.data(), nullptr, &raw,
                                                                          record.geometry.size(), wkbVariantIso);
                    const std::unique_ptr<OGRGeometry> original(raw);
                    if (!record.bounds || !original || decoded != OGRERR_NONE) {
                        invalid = true;
                        return;
                    }
                    if (original->getDimension() != 2) {
                        // Passage surveys can legitimately be linear. They
                        // do not form areal inheritance regions.
                        if (!chartFeatureType(record, {"M_SREL", "QualityOfSurvey"})) invalid = true;
                        return;
                    }
                    if (regions.size() == maximumRegions) throw ResourcePressure("Chart metadata region limit");
                    const auto bytes = regionStorage(record);
                    const auto priorReservation = reservation.bytes();
                    if (bytes > maximumCacheBytes - cacheBytes || !reservation.tryGrow(bytes)) {
                        throw ResourcePressure("Chart metadata cache limit");
                    }
                    try {
                        partition->add(*original, regions.size());
                    } catch (const ResourcePressure&) {
                        reservation.shrink(priorReservation);
                        throw;
                    } catch (const std::runtime_error&) {
                        reservation.shrink(priorReservation);
                        invalid = true;
                        return;
                    }
                    regions.push_back({ordinal, record, fullPrecisionBounds(record)});
                    cacheBytes += bytes;
                }, stop);
        } catch (const ResourcePressure&) {
            pressure = true;
        } catch (const std::runtime_error&) {
            if (!stop.stop_requested()) throw;
        }
    }

    bool complete() const { return loaded && !invalid && !pressure; }

    std::vector<std::size_t> at(GeoPoint point) const {
        if (!partition || !within(point, extent)) return {};
        return partition->covering(point.longitude, point.latitude);
    }

    SpatialMetadata resolve(std::span<const std::size_t> indices, MetadataQuery query, bool inside,
                            bool datumOnly = false) const {
        const bool incomplete = !complete() || !inside;
        Resolution resolution(dataset, query, incomplete, pressure, datumOnly);
        if (query.feature) resolution.feature(*query.feature, dataset.metadata.standard == EncStandard::s101);
        for (const auto& record : query.associated) resolution.association(record);
        for (const auto index : indices) {
            if (index < regions.size()) resolution.area(regions[index]);
        }
        resolution.defaults(dataset.metadata);
        auto result = std::move(resolution).finish();
        if (incomplete) {
            for (auto& field : result.fields) {
                const auto method = field.observations.front().method;
                if (method == geographicArea || (method == datasetDefault && datumCategory(field.category))) {
                    field.incomplete = true;
                }
            }
        }
        return result;
    }

    StoredDatasetMetadata dataset;
    FeatureQueryExtent extent;
    std::shared_ptr<ResourceManager> resources;
    ResourceReservation reservation;
    std::size_t cacheBytes{};
    bool loaded{}, invalid{}, pressure{}, operationPressure{};
    std::vector<SpatialMetadataRegion> regions;
    std::unique_ptr<SpatialPartition> partition;
};

SpatialMetadataResolver::SpatialMetadataResolver(const FeatureStore& store, StoredDatasetMetadata dataset,
    FeatureQueryExtent extent, std::shared_ptr<ResourceManager> resources, std::stop_token stop)
    : impl_(std::make_unique<Impl>(store, std::move(dataset), extent, std::move(resources), stop)) {}

SpatialMetadataResolver::~SpatialMetadataResolver() = default;

SpatialMetadata SpatialMetadataResolver::at(GeoPoint point, const ChartFeature* feature,
    std::span<const ChartFeature> associated) const {
    return at(point, {feature, associated, {}, false, {}});
}

SpatialMetadata SpatialMetadataResolver::at(GeoPoint point, MetadataQuery query) const {
    if (!std::isfinite(point.longitude) || !std::isfinite(point.latitude)) return impl_->resolve({}, query, false);
    point.longitude = normalLongitude(point.longitude);
    try {
        return impl_->resolve(impl_->at(point), query, within(point, impl_->extent));
    } catch (const ResourcePressure&) {
        impl_->operationPressure = true;
        auto result = impl_->resolve({}, query, false);
        result.resourcePressure = true;
        return result;
    }
}

SoundingMetadata SpatialMetadataResolver::soundingAt(GeoPoint point, MetadataQuery query) const {
    if (!std::isfinite(point.longitude) || !std::isfinite(point.latitude)) return {{}, {}, true, false};
    point.longitude = normalLongitude(point.longitude);
    try {
        const auto resolved = impl_->resolve(impl_->at(point), query, within(point, impl_->extent), true);
        const auto* datum = resolved.find(soundingDatum);
        const auto* units = resolved.value(depthUnits);
        return {datum && datum->value() ? std::optional{*datum->value()} : std::nullopt,
                units ? std::optional{*units} : std::nullopt, !datum || !datum->value() || !units,
                datum && datum->ambiguous};
    } catch (const ResourcePressure&) {
        impl_->operationPressure = true;
        return {{}, {}, true, false};
    }
}

SpatialMetadata SpatialMetadataResolver::inRegions(std::span<const std::size_t> regions, const ChartFeature* feature,
    std::span<const ChartFeature> associated) const {
    return inRegions(regions, {feature, associated, {}, false, {}});
}

SpatialMetadata SpatialMetadataResolver::inRegions(std::span<const std::size_t> regions, MetadataQuery query) const {
    return impl_->resolve(regions, query, true);
}

void SpatialMetadataResolver::batch(std::span<const GeoPoint> points,
    const std::function<void(std::size_t, const SpatialMetadata&)>& consume, MetadataQuery query, std::stop_token stop) const {
    for (std::size_t i = 0; i < points.size() && !stop.stop_requested(); ++i) consume(i, at(points[i], query));
}

const std::vector<SpatialMetadataRegion>& SpatialMetadataResolver::regions() const { return impl_->regions; }
bool SpatialMetadataResolver::complete() const { return impl_->complete(); }
bool SpatialMetadataResolver::resourcePressure() const { return impl_->pressure || impl_->operationPressure; }

bool SpatialMetadataResolver::visitGeometry(const OGRGeometry& geometry,
    const std::function<void(const OGRGeometry&, const SpatialMetadata&)>& consume, MetadataQuery query,
    std::stop_token stop) const {
    if (!impl_->partition) return false;
    std::exception_ptr consumerFailure;
    try {
        impl_->partition->visit(geometry, [&](const OGRGeometry& piece, std::span<const std::size_t> indices) {
            const auto metadata = inRegions(indices, query);
            try {
                consume(piece, metadata);
            } catch (...) {
                consumerFailure = std::current_exception();
                throw;
            }
        }, stop);
    } catch (const ResourcePressure&) {
        if (consumerFailure) std::rethrow_exception(consumerFailure);
        impl_->operationPressure = true;
        return false;
    } catch (const std::runtime_error&) {
        if (consumerFailure) std::rethrow_exception(consumerFailure);
        return false;
    }
    return complete() && !stop.stop_requested();
}

} // namespace chart
