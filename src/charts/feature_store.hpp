/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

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

// A file-backed catalogue with indexed geographic and text queries, independent
// of loaded meshes, rendering state and portrayal filters. Thread-safe per handle.
class FeatureStore {
public:
    enum class Mode { readOnly, readWrite };

    explicit FeatureStore(const std::filesystem::path& database, Mode mode = Mode::readWrite);
    ~FeatureStore();

    // The caller supplies a stable source key and an optional member name for
    // exchange sets. Fingerprints identify complete source versions.
    [[nodiscard]] bool contains(std::string_view source, std::string_view member,
                                std::string_view fingerprint) const;
    void replace(std::string_view source, std::string_view member, std::string_view fingerprint,
                 const ChartDataset& dataset, std::stop_token stop = {});
    void removeOlderMembers(std::string_view source, std::string_view fingerprint);

    [[nodiscard]] std::vector<FeatureSearchResult> search(const FeatureSearch& query) const;
    [[nodiscard]] std::optional<StoredFeature> feature(std::string_view source, std::string_view member,
                                                       std::string_view sourceId) const;
    // Returns the complete ingested model in source record order. A legacy
    // search index remains searchable until the chart is reopened and indexed.
    [[nodiscard]] std::optional<ChartDataset> dataset(std::string_view source, std::string_view member) const;
    // Sorts by distance to chart geometry in a local azimuthal equidistant
    // projection. The radius is nautical miles and input is WGS 84 degrees.
    [[nodiscard]] std::vector<NearbyFeature> nearby(double lon, double lat, double radiusNm,
                                                    std::string_view type = {}, std::size_t limit = 50) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace chart
