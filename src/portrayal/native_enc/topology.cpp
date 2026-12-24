/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/native_enc/detail.hpp"

namespace chart {

namespace native_enc_detail {

Geos::Geos() : context(GEOS_init_r()) {
    if (!context) {
        throw std::runtime_error("Cannot initialize the GEOS geometry engine");
    }
}

ApproximateEdges index_approximate_edges(GDALDataset& dataset) {
    ApproximateEdges edges;
    for_each_approximate_edge(dataset, [&](int id, const OGRLineString& line) {
        auto& segments = edges[id];
        segments.reserve(line.getNumPoints() - 1);
        for (int i = 1; i < line.getNumPoints(); ++i) segments.push_back(segment_at(line, i));
    });
    return edges;
}

NodeQualities index_node_qualities(GDALDataset& dataset) {
    NodeQualities qualities;
    auto* layer = dataset.GetLayerByName("IsolatedNode");
    if (!layer) return qualities;
    layer->ResetReading();
    for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
         feature.reset(layer->GetNextFeature())) {
        const auto quality = feature->GetFieldAsInteger("QUAPOS");
        if (quality >= 1 && quality <= 11) {
            qualities.emplace(feature->GetFieldAsInteger("RCID"), static_cast<std::uint8_t>(quality));
        }
    }
    return qualities;
}

std::uint8_t linked_node_quality(const ChartRow& feature, const NodeQualities& qualities,
                                 const EncTopology* topology) {
    if (topology) return topology->nodeQuality(feature);
    const auto node = qualities.empty() ? std::nullopt : isolatedNode(feature);
    const auto found = node ? qualities.find(static_cast<int>(*node)) : qualities.end();
    return found == qualities.end() ? 0 : found->second;
}

std::set<SourceSegment> linked_approximate_segments(const ChartRow& feature, const ApproximateEdges& edges,
                                                   const EncTopology* topology) {
    if (topology) return topology->approximateSegments(feature);
    std::set<SourceSegment> segments;
    if (edges.empty()) return segments;
    for_each_edge(feature, [&](std::int64_t id) {
        const auto edge = edges.find(static_cast<int>(id));
        if (edge != edges.end()) segments.insert(edge->second.begin(), edge->second.end());
    });
    return segments;
}

bool underwater_hazard(std::string_view acronym) {
    return acronym == "OBSTRN" || acronym == "UWTROC" || acronym == "WRECKS";
}

void checkPortrayalStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("ENC portrayal canceled");
}

} // namespace native_enc_detail

} // namespace chart
