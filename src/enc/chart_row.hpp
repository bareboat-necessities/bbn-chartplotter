/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "enc/feature_model.hpp"
#include "enc/s57_vocabulary.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

class OGRGeometry;

namespace chart {

// The portrayal's view of one chart record. Every standard answers to the same
// fields: S-57 and Inland ENC with their encoded attributes, S-101 and OSEA
// with the feature catalogue's. It borrows the record's attributes.
class ChartRow {
public:
    ChartRow(const ChartFeature& feature, EncStandard standard);

    [[nodiscard]] const ChartFeature& source() const { return *feature_; }
    [[nodiscard]] bool native() const { return native_; }
    [[nodiscard]] const OGRGeometry* geometry() const { return geometry_.get(); }
    void setGeometry(std::shared_ptr<const OGRGeometry> geometry) { geometry_ = std::move(geometry); }
    // One for points, two for curves and three for surfaces.
    [[nodiscard]] int primitive() const;

    [[nodiscard]] const std::vector<FeatureAttribute>& attributes() const {
        return native_ ? feature_->attributes : feature_->sourceAttributes;
    }
    // OSEA repeats an assembly's name on every part. Only the structure draws it.
    [[nodiscard]] bool hides(std::string_view name) const { return component_ && name.starts_with("featureName"); }
    // Null when the producer left the value out or marked it as unknown.
    [[nodiscard]] const AttributeValue* value(Field name) const;
    [[nodiscard]] std::optional<double> number(Field name) const;
    // Encoded text. Other types are empty.
    [[nodiscard]] std::string_view text(Field name) const;
    [[nodiscard]] std::span<const std::int64_t> integers(Field name) const;

    // A view that outlives the record it was read from.
    [[nodiscard]] ChartRow retained() const;

private:
    const ChartFeature* feature_;
    bool native_;
    bool component_;
    std::shared_ptr<const OGRGeometry> geometry_;
    std::shared_ptr<const ChartFeature> owned_;
};

// Attribute text in the spelling of GDAL, which the S-57 conversions parse.
std::string portrayalText(const AttributeValue& value);

} // namespace chart
