/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace chart {

enum class EncStandard { s57, s101, openSeaMap };
constexpr std::string_view chartStandardName(EncStandard standard) {
    switch (standard) {
        case EncStandard::s57: return "S-57";
        case EncStandard::s101: return "S-101";
        case EncStandard::openSeaMap: return "OpenSeaMap/OSM";
    }
    return {};
}
enum class RecordKind { feature, information, spatial };
enum class ChartRecordLinks { required, optional };

// A verified source generation. An exchange-set member uses its path within
// the archive. Provider identifiers and cell names live in the inventory and metadata.
struct DatasetVersionRef {
    std::string source;
    std::string member;
    std::string fingerprint;

    bool operator==(const DatasetVersionRef&) const = default;
};

using AttributeValue = std::variant<std::monostate, std::int64_t, double, bool, std::string,
                                    std::vector<std::int64_t>, std::vector<double>, std::vector<std::string>>;

struct FeatureAttribute {
    std::string code;
    AttributeValue value;
};

struct FeatureBounds {
    double minX{};
    double minY{};
    double maxX{};
    double maxY{};
};

struct FeatureLink {
    RecordKind kind{RecordKind::feature};
    std::string targetLayer;
    std::string targetId;
    std::string association;
    std::string role;
};

struct ChartFeature {
    RecordKind kind{RecordKind::feature};
    std::string sourceId;
    std::string sourceType;
    std::string type;
    std::string conversion;
    std::vector<FeatureAttribute> attributes;
    std::vector<FeatureAttribute> sourceAttributes;
    std::vector<FeatureLink> links;
    // ISO WKB in the source horizontal CRS, retaining sounding Z and polygon holes.
    std::vector<std::uint8_t> geometry;
    std::optional<FeatureBounds> bounds;
    double scaleMinimum{}; // Maximum display denominator. Zero means unspecified.
    double scaleMaximum{}; // Minimum display denominator. Zero means unspecified.
};

struct DatasetMetadata {
    EncStandard standard{EncStandard::s57};
    std::string cell;
    std::string edition;
    std::string update;
    std::string producer;
    std::string horizontalCrs;
    std::string depthUnits;
    std::string elevationUnits;
    std::string depthDatum;
    std::string elevationDatum;
    unsigned compilationScale{};
    unsigned usageBand{};
    std::vector<FeatureAttribute> sourceAttributes;
};

struct ChartDataset {
    DatasetMetadata metadata;
    std::vector<ChartFeature> features;
};

using ChartRecordConsumer = std::function<void(const ChartFeature&)>;
using ChartRecordReplay = std::function<void(const ChartRecordConsumer&)>;
using IndexedChartRecordConsumer = std::function<void(const ChartFeature&, std::size_t)>;
using ChartRecordKindReplay = std::function<void(RecordKind, const IndexedChartRecordConsumer&)>;
using ChartSourceTypeReplay = std::function<void(std::span<const std::string_view>, ChartRecordLinks,
                                                 const IndexedChartRecordConsumer&, std::stop_token)>;

struct ChartRecordSource {
    DatasetMetadata metadata;
    ChartRecordReplay replay;
    ChartRecordKindReplay filteredReplay{};
    ChartSourceTypeReplay sourceTypeReplay{};

    // A filtered replay reports each record's original 1-based ordinal.
    void replayKind(RecordKind kind, const IndexedChartRecordConsumer& consume) const {
        if (filteredReplay) {
            filteredReplay(kind, consume);
            return;
        }
        std::size_t ordinal{};
        replay([&](const ChartFeature& record) {
            ++ordinal;
            if (record.kind == kind) consume(record, ordinal);
        });
    }

    // Select original source classes across record kinds and preserve their ordinals.
    // Ignore associations in the consumer when link loading is optional.
    void replaySourceTypes(std::span<const std::string_view> types, ChartRecordLinks links,
                           const IndexedChartRecordConsumer& consume, std::stop_token stop = {}) const {
        if (types.empty()) return;
        if (stop.stop_requested()) throw std::runtime_error("ENC record replay canceled");
        if (sourceTypeReplay) {
            sourceTypeReplay(types, links, consume, stop);
        } else {
            std::size_t ordinal{};
            replay([&](const ChartFeature& record) {
                if (stop.stop_requested()) throw std::runtime_error("ENC record replay canceled");
                ++ordinal;
                if (std::ranges::find(types, record.sourceType) != types.end()) consume(record, ordinal);
            });
        }
        if (stop.stop_requested()) throw std::runtime_error("ENC record replay canceled");
    }
};

// Borrows the dataset's records until the last replay has completed.
inline ChartRecordSource chartRecords(const ChartDataset& dataset) {
    return {dataset.metadata, [&dataset](const ChartRecordConsumer& consume) {
        for (const auto& record : dataset.features) consume(record);
    }};
}

const AttributeValue* featureAttribute(const std::vector<FeatureAttribute>& attributes, std::string_view code);
std::string attributeText(const AttributeValue& value);

// An Inland ENC remains encoded in S-57. Its independent product profile
// and edition are carried in DSID_PRSP and DSID_PRED.
bool isInlandEnc(const DatasetMetadata& metadata);
std::string_view inlandEncProfileVersion(const DatasetMetadata& metadata);

// Format detection uses the ISO 8211 directory, with a filename fallback for
// unreadable cells. Both standards use .000, .001, etc. for cells and updates.
bool isS101Cell(const std::filesystem::path& path);
ChartDataset readChartDataset(const std::filesystem::path& path, std::stop_token stop = {});

// Spool normalized features in source order. The returned replay owns the
// temporary file and keeps only the current record in memory.
ChartRecordSource spoolChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                   std::stop_token stop = {});
ChartRecordSource spoolNormalizedChartDataset(DatasetMetadata metadata, const std::filesystem::path& workspace,
                                             const ChartRecordReplay& decode, std::stop_token stop = {});
ChartRecordSource spoolS57ChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                      std::size_t workingBytes, std::stop_token stop = {});

} // namespace chart
