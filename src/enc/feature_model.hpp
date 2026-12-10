/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace chart {

enum class EncStandard { s57, s101 };
enum class RecordKind { feature, information, spatial };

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

const AttributeValue* featureAttribute(const std::vector<FeatureAttribute>& attributes, std::string_view code);
std::string attributeText(const AttributeValue& value);

// Format detection uses the ISO 8211 directory, with a filename fallback for
// unreadable cells. Both standards use .000, .001, etc. for cells and updates.
bool isS101Cell(const std::filesystem::path& path);
ChartDataset readChartDataset(const std::filesystem::path& path, std::stop_token stop = {});

} // namespace chart
