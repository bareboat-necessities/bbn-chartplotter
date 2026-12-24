/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/chart_row.hpp"

#include "enc/feature_model_gdal.hpp"

#include <cpl_conv.h>
#include <ogr_geometry.h>

#include <cstdio>
#include <stdexcept>
#include <variant>

namespace chart {

std::unique_ptr<OGRGeometry> featureGeometry(const ChartFeature& feature) {
    if (feature.geometry.empty()) return nullptr;
    OGRGeometry* geometry{};
    if (OGRGeometryFactory::createFromWkb(feature.geometry.data(), nullptr, &geometry, feature.geometry.size(),
                                         wkbVariantIso) != OGRERR_NONE) {
        throw std::runtime_error("Cannot read chart geometry for " + feature.sourceId);
    }
    return std::unique_ptr<OGRGeometry>(geometry);
}

ChartRow::ChartRow(const ChartFeature& feature, EncStandard standard)
    : feature_(&feature), native_(standard == EncStandard::s101),
      component_(native_ && featureAttribute(feature.sourceAttributes, "osea:component")), geometry_(featureGeometry(feature)) {
}

int ChartRow::primitive() const {
    if (!native_) return static_cast<int>(number("PRIM").value_or(0));
    return geometry_ ? geometry_->getDimension() + 1 : 0;
}

const AttributeValue* ChartRow::value(Field name) const {
    if (hides(name.s101)) return nullptr;
    const auto* value = featureAttribute(attributes(), name.in(native_));
    return value && !std::holds_alternative<std::monostate>(*value) ? value : nullptr;
}

std::optional<double> ChartRow::number(Field name) const {
    const auto* found = value(name);
    if (!found) return std::nullopt;
    if (const auto* integer = std::get_if<std::int64_t>(found)) return static_cast<double>(*integer);
    if (const auto* real = std::get_if<double>(found)) return *real;
    if (const auto* string = std::get_if<std::string>(found)) return CPLAtof(string->c_str());
    return 0;
}

std::string_view ChartRow::text(Field name) const {
    const auto* found = value(name);
    const auto* string = found ? std::get_if<std::string>(found) : nullptr;
    return string ? std::string_view(*string) : std::string_view{};
}

std::span<const std::int64_t> ChartRow::integers(Field name) const {
    const auto* found = value(name);
    const auto* list = found ? std::get_if<std::vector<std::int64_t>>(found) : nullptr;
    return list ? std::span(*list) : std::span<const std::int64_t>{};
}

ChartRow ChartRow::retained() const {
    auto copy = *this;
    auto feature = std::make_shared<ChartFeature>(*feature_);
    feature->geometry = {};
    copy.owned_ = std::move(feature);
    copy.feature_ = copy.owned_.get();
    return copy;
}

std::string portrayalText(const AttributeValue& value) {
    if (const auto* texts = std::get_if<std::vector<std::string>>(&value)) {
        return '(' + std::to_string(texts->size()) + ':' + attributeText(value) + ')';
    }
    const auto* real = std::get_if<double>(&value);
    if (!real) return attributeText(value);
    // Whole numbers stay free of an exponent, so scales also parse as integers.
    char buffer[32];
    const auto length = std::snprintf(buffer, sizeof(buffer), "%.15g", *real);
    return {buffer, static_cast<std::size_t>(length)};
}

} // namespace chart
