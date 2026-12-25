/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "core/shared_name.hpp"

#include <algorithm>
#include <memory>
#include <array>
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

using FeatureName = SharedName;
// The compiled crosswalk is fixed. Each source replay gets a private
// dictionary for additional names, including national extensions.
class FeatureVocabulary final : public NameScope {
public:
    FeatureVocabulary();
};

enum class EncStandard { s57, s101 };
enum class RecordKind { feature = 0, information = 1, spatial = 2 };
enum class ChartRecordLinks { required, optional };

// A verified source generation. An exchange-set member uses its path within
// the archive. Path-backed sources use filesystem::path::generic_string(),
// matching the inventory's persisted keys on every platform. Provider
// identifiers and cell names live in the inventory and metadata.
struct DatasetVersionRef {
    std::string source;
    std::string member;
    std::string fingerprint;

    bool operator==(const DatasetVersionRef&) const = default;
};

struct SharedField;
using AttributeValue = std::variant<std::monostate, std::int64_t, double, bool, std::string,
                                    std::vector<std::int64_t>, std::vector<double>, std::vector<std::string>,
                                    std::shared_ptr<const SharedField>>;

struct SharedField {
    AttributeValue value;
};

class FeatureAttribute {
public:
    FeatureName code;
    FeatureAttribute() = default;
    FeatureAttribute(FeatureName name, AttributeValue value) : code(std::move(name)), storage_(std::move(value)) {}

    const AttributeValue& value() const {
        if (const auto* shared = std::get_if<std::shared_ptr<const SharedField>>(&storage_)) return (*shared)->value;
        return storage_;
    }
    // Share only external buffers large enough to pay for the owner. Scalars,
    // short names and ordinary small lists stay inline in the existing variant.
    bool shareable() const;
    FeatureAttribute alias(FeatureName name) {
        if (shareable()) storage_ = std::make_shared<const SharedField>(std::move(storage_));
        return {std::move(name), storage_};
    }
private:
    AttributeValue storage_;
};

// The file and inspection interfaces continue to expose the original text.
// Keep nonstandard explanations supplied by external records losslessly.
class Conversion {
public:
    static constexpr std::string_view modeledDepth = "Supplementary modeled depth for inspection only";
    enum class Status : std::uint8_t { none = 0, crosswalk = 1, unmapped = 2, inlandId = 3, inlandMapped = 4, inlandLimited = 5, custom = 6 };
    static constexpr std::array<std::string_view, 6> descriptions{
        "", "S-65 Annex B feature crosswalk; source values retained",
        "No implemented S-101 feature mapping; source values retained",
        "Inland ENC 2.4 feature identification only", "Inland ENC 2.4 feature with supported portrayal",
        "Inland ENC object with limited semantic and portrayal coverage"};
    Conversion() = default;
    Conversion(Status status) : status_(status) {}
    Conversion& operator=(std::string_view text) {
        const auto it = std::ranges::find(descriptions, text);
        status_ = static_cast<Status>(it - descriptions.begin());
        other_ = status_ == Status::custom ? FeatureName(text) : FeatureName{};
        return *this;
    }
    operator std::string_view() const {
        return status_ == Status::custom ? std::string_view(other_) : descriptions[static_cast<unsigned>(status_)];
    }
    bool empty() const { return status_ == Status::none; }
    bool operator==(const Conversion&) const = default;
private:
    Status status_{};
    FeatureName other_;
};

struct FeatureBounds {
    double minX{};
    double minY{};
    double maxX{};
    double maxY{};
};

struct FeatureLink {
    RecordKind kind{RecordKind::feature};
    FeatureName targetLayer;
    std::string targetId;
    FeatureName association;
    FeatureName role;
};

struct ChartFeature {
    RecordKind kind{RecordKind::feature};
    std::string sourceId;
    FeatureName sourceType;
    FeatureName type;
    Conversion conversion;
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
// Match the original and normalized class before materializing the record.
// The predicate may depend on earlier records (e.g. finding the first coverage).
using ChartClassFilter = std::function<bool(std::string_view sourceType, std::string_view type)>;
using ChartRecordKindReplay = std::function<void(RecordKind, const IndexedChartRecordConsumer&, const ChartClassFilter&)>;
using ChartSourceTypeReplay = std::function<void(std::span<const std::string_view>, ChartRecordLinks,
                                                 const IndexedChartRecordConsumer&, std::stop_token)>;

struct ChartRecordSource {
    DatasetMetadata metadata;
    ChartRecordReplay replay;
    ChartRecordKindReplay filteredReplay{};
    ChartSourceTypeReplay sourceTypeReplay{};

    // A filtered replay reports each record's original 1-based ordinal.
    void replayKind(RecordKind kind, const IndexedChartRecordConsumer& consume,
                    const ChartClassFilter& select = {}) const {
        if (filteredReplay) {
            filteredReplay(kind, consume, select);
            return;
        }
        std::size_t ordinal{};
        replay([&](const ChartFeature& record) {
            ++ordinal;
            if (record.kind == kind && (!select || select(record.sourceType, record.type))) consume(record, ordinal);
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
                if (std::ranges::find(types, std::string_view(record.sourceType)) != types.end()) consume(record, ordinal);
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
// Of the last update that was applied, as the producer wrote it.
std::string datasetIssueDate(const DatasetMetadata& metadata);
std::string_view inlandEncProfileVersion(const DatasetMetadata& metadata);

// Format detection uses the ISO 8211 directory, with a filename fallback for
// unreadable cells. Both standards use .000, .001, etc. for cells and updates.
bool isS101Cell(const std::filesystem::path& path);
ChartDataset readChartDataset(const std::filesystem::path& path, std::stop_token stop = {});

// Spool normalized features in source order. The returned replay owns the
// bounded buffer and spills to a temporary file when it fills.
ChartRecordSource spoolChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                   std::stop_token stop = {}, std::size_t recordBufferBytes = 0);
ChartRecordSource spoolS57ChartDataset(const std::filesystem::path& path, const std::filesystem::path& workspace,
                                      std::size_t workingBytes, std::stop_token stop = {}, std::size_t recordBufferBytes = 0);
// The same spool for a format that GDAL does not read.
using ChartRecordReader = std::function<DatasetMetadata(const ChartRecordConsumer&)>;
ChartRecordSource spoolChartRecords(const ChartRecordReader& read, const std::filesystem::path& workspace,
                                   std::stop_token stop = {}, std::size_t recordBufferBytes = 0);

} // namespace chart
