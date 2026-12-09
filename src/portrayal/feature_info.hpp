/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <iosfwd>
#include <memory>
#include <span>
#include <string_view>

namespace chart {

std::string feature_attribute(std::string_view code, std::string_view value);
std::string feature_title(const FeatureInfo& feature);
void write_feature_info(std::ostream& out, std::span<const FeatureInfo> features, std::string_view acronym);

struct FeatureHit {
    const FeatureInfo* feature;
    std::optional<double> sounding_depth;
    double distance;
};

class FeatureIndex {
public:
    explicit FeatureIndex(std::span<const FeatureInfo> features);
    ~FeatureIndex();
    FeatureIndex(const FeatureIndex&) = delete;
    FeatureIndex& operator=(const FeatureIndex&) = delete;

    std::vector<FeatureHit> pick(double x, double y, double tolerance, double scale_denominator) const;

private:
    class Index;
    std::unique_ptr<Index> index_;
};

} // namespace chart
