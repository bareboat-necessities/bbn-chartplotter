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

SourceSegment segment_at(const OGRLineString& source, int end) {
    const SourcePosition first{source.getX(end - 1), source.getY(end - 1)};
    const SourcePosition second{source.getX(end), source.getY(end)};
    return first <= second ? SourceSegment{first, second} : SourceSegment{second, first};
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
    if (!topology && qualities.empty()) return 0;
    const auto record_ids = feature.integers("NAME_RCID");
    const auto record_names = feature.integers("NAME_RCNM");
    constexpr int isolated_node_record = 110;
    if (record_ids.size() != 1 || record_names.size() != 1 || record_names[0] != isolated_node_record) return 0;
    const auto id = static_cast<int>(record_ids[0]);
    if (topology) return topology->nodeQuality(id);
    const auto found = qualities.find(id);
    return found == qualities.end() ? 0 : found->second;
}

std::set<SourceSegment> linked_approximate_segments(const ChartRow& feature, const ApproximateEdges& edges,
                                                   const EncTopology* topology) {
    std::set<SourceSegment> segments;
    if (!topology && edges.empty()) return segments;
    const auto record_ids = feature.integers("NAME_RCID");
    const auto record_names = feature.integers("NAME_RCNM");
    if (record_ids.size() != record_names.size()) return segments;
    constexpr int edge_record = 130;
    for (std::size_t index = 0; index < record_ids.size(); ++index) {
        if (record_names[index] != edge_record) continue;
        const auto id = static_cast<int>(record_ids[index]);
        if (topology) {
            topology->approximateEdge(id, [&](const OGRLineString& line) {
                for (int i = 1; i < line.getNumPoints(); ++i) segments.insert(segment_at(line, i));
            });
        } else if (const auto edge = edges.find(id); edge != edges.end()) {
            segments.insert(edge->second.begin(), edge->second.end());
        }
    }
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
