/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model_gdal.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace chart {

// Differences between a chart and the feature catalogue, as reported by
// GDAL's S-101 driver. A chart may use names, listed values or record layouts
// of another edition. Everything else the driver complains about is damage.
class S101ReaderMessages {
public:
    S101ReaderMessages();
    ~S101ReaderMessages();
    S101ReaderMessages(const S101ReaderMessages&) = delete;
    S101ReaderMessages& operator=(const S101ReaderMessages&) = delete;

    [[nodiscard]] bool editionOnly() const { return any_ && damage_.empty(); }
    // The first message that is not an edition difference.
    [[nodiscard]] const std::string& damage() const { return damage_; }
    [[nodiscard]] const std::string& failure() const { return damage_.empty() ? first_ : damage_; }
    // Unknown names in order of appearance, without duplicates.
    [[nodiscard]] std::string names() const;

private:
    void add(std::string_view message);

    std::vector<std::string> names_;
    std::string first_;
    std::string damage_;
    bool any_{};
};

// The unknown name in an edition difference, empty for a layout difference.
// No value means that the message reports damage.
std::optional<std::string> s101EditionDifference(std::string_view message);

// Open strictly. Only edition differences allow a second, relaxed reading,
// which leaves its unknown names in the metadata item s101RelaxedNames.
// Updates that do not apply are left out, and s101UpdateProblem says why.
GdalChart openS101Dataset(const std::filesystem::path& path);

// The association of a spatial link that suppresses the drawing of a curve.
inline constexpr std::string_view s101MaskAssociation = "mask";

// Names of edition 1.x in the terms of the current feature catalogue.
void renameS101TestEdition(ChartFeature& feature);

} // namespace chart
