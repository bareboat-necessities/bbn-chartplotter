/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/safety_edges.hpp"
#include "portrayal/enc.hpp"

#include <gdal_priv.h>
#include <ogrsf_frmts.h>

#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <unordered_map>
#include <utility>

namespace chart {
namespace {

// S-57 spatial record names for topological edges and their endpoint nodes.
constexpr int edge_record = 130;
constexpr int connected_node_record = 120;

enum EdgeRole : std::uint8_t {
    safe_depth = 1 << 0,
    unsafe_depth = 1 << 1,
    explicit_contour = 1 << 2,
    land_or_unsurveyed = 1 << 3,
    land_structure = 1 << 4,
    inland_water = 1 << 5,
    shared_depth = 1 << 6,
};

using EdgeRoles = std::unordered_map<int, std::uint8_t>;
using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;

struct Coordinates {
    double longitude;
    double latitude;
};

using NodeIndex = std::unordered_map<int, Coordinates>;

void for_each_feature(OGRLayer* layer, const auto& visit) {
    if (!layer) return;
    layer->ResetReading();
    for (Feature feature(layer->GetNextFeature(), OGRFeature::DestroyFeature); feature;
         feature.reset(layer->GetNextFeature())) {
        visit(*feature);
    }
    layer->ResetReading();
}

std::span<const int> integer_list(const OGRFeature& feature, const char* field) {
    const auto index = feature.GetFieldIndex(field);
    if (index < 0) return {};
    int count{};
    const auto* values = feature.GetFieldAsIntegerList(index, &count);
    if (!values || count <= 0) return {};
    return {values, static_cast<std::size_t>(count)};
}

void for_each_edge_link(const OGRFeature& feature, const auto& visit) {
    const auto record_names = integer_list(feature, "NAME_RCNM");
    const auto record_ids = integer_list(feature, "NAME_RCID");
    if (record_names.size() != record_ids.size()) return;
    for (std::size_t i = 0; i < record_ids.size(); ++i) {
        if (record_names[i] == edge_record && record_ids[i] > 0) visit(record_ids[i]);
    }
}

double depth_minimum(const OGRFeature& feature) {
    const auto index = feature.GetFieldIndex("DRVAL1");
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) return -1;
    const auto value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && value != s57_empty_number ? value : -1;
}

void mark_depth_areas(GDALDataset& dataset, double safety_contour, EdgeRoles& edges) {
    for (const auto* name : {"DEPARE", "DRGARE"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            if (feature.GetFieldAsInteger("PRIM") != 3) return;
            const auto role = depth_minimum(feature) >= safety_contour ? safe_depth : unsafe_depth;
            for_each_edge_link(feature, [&](int id) {
                auto& adjacent = edges[id];
                if (adjacent & (safe_depth | unsafe_depth)) adjacent |= shared_depth;
                adjacent |= role;
            });
        });
    }
}

void mark_adjacent_features(GDALDataset& dataset, double safety_contour, EdgeRoles& edges) {
    const auto mark = [&](const OGRFeature& feature, std::uint8_t role) {
        for_each_edge_link(feature, [&](int id) {
            if (auto edge = edges.find(id); edge != edges.end()) edge->second |= role;
        });
    };
    for_each_feature(dataset.GetLayerByName("DEPCNT"), [&](const OGRFeature& feature) {
        const auto depth = feature.GetFieldIndex("VALDCO");
        if (depth >= 0 && feature.IsFieldSetAndNotNull(depth) &&
            feature.GetFieldAsDouble(depth) == safety_contour) {
            mark(feature, explicit_contour);
        }
    });
    for_each_feature(dataset.GetLayerByName("LNDARE"), [&](const OGRFeature& feature) {
        mark(feature, land_or_unsurveyed | land_structure);
    });
    for_each_feature(dataset.GetLayerByName("UNSARE"), [&](const OGRFeature& feature) {
        mark(feature, land_or_unsurveyed);
    });
    for (const auto* name : {"RIVERS", "LAKARE", "CANALS", "DOCARE", "LOKBSN"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            mark(feature, inland_water);
        });
    }
    for (const auto* name : {"GATCON", "CAUSWY"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            mark(feature, land_structure);
        });
    }
    for (const auto* name : {"SLCONS", "DAMCON"}) {
        for_each_feature(dataset.GetLayerByName(name), [&](const OGRFeature& feature) {
            const auto index = feature.GetFieldIndex("WATLEV");
            const int water_level = index >= 0 && feature.IsFieldSetAndNotNull(index)
                ? feature.GetFieldAsInteger(index) : 0;
            if (water_level == 0 || water_level == 1 || water_level == 2 || water_level == 6 ||
                water_level == s57_empty_number) {
                mark(feature, land_structure);
            }
        });
    }
}

bool is_supplementary_boundary(std::uint8_t roles) {
    if (!(roles & safe_depth) || (roles & explicit_contour)) return false;
    if (roles & unsafe_depth) return true;
    if (roles & shared_depth) return false;
    constexpr auto unsafe_on_land = land_or_unsurveyed | land_structure;
    return (roles & unsafe_on_land) == unsafe_on_land && !(roles & inland_water);
}

NodeIndex connected_nodes(OGRLayer& layer) {
    NodeIndex nodes;
    for_each_feature(&layer, [&](const OGRFeature& feature) {
        const auto* geometry = feature.GetGeometryRef();
        const auto id = feature.GetFieldAsInteger("RCID");
        if (!geometry || geometry->IsEmpty() || wkbFlatten(geometry->getGeometryType()) != wkbPoint || id <= 0) {
            return;
        }
        const auto* point = geometry->toPoint();
        if (std::isfinite(point->getX()) && std::isfinite(point->getY())) {
            nodes.emplace(id, Coordinates{point->getX(), point->getY()});
        }
    });
    return nodes;
}

void append_point(OGRLineString& line, double longitude, double latitude) {
    const auto last = line.getNumPoints() - 1;
    if (last < 0 || line.getX(last) != longitude || line.getY(last) != latitude) {
        line.addPoint(longitude, latitude);
    }
}

bool spatial_edge(const OGRFeature& feature, const NodeIndex& nodes, OGRLineString& line) {
    if (feature.GetFieldAsInteger("NAME_RCNM_0") != connected_node_record ||
        feature.GetFieldAsInteger("NAME_RCNM_1") != connected_node_record) {
        return false;
    }
    auto start = nodes.find(feature.GetFieldAsInteger("NAME_RCID_0"));
    auto end = nodes.find(feature.GetFieldAsInteger("NAME_RCID_1"));
    if (start == nodes.end() || end == nodes.end()) return false;
    if (feature.GetFieldAsInteger("TOPI_0") == 2 && feature.GetFieldAsInteger("TOPI_1") == 1) {
        std::swap(start, end);
    }
    const auto* geometry = feature.GetGeometryRef();
    append_point(line, start->second.longitude, start->second.latitude);
    if (geometry && !geometry->IsEmpty()) {
        if (wkbFlatten(geometry->getGeometryType()) != wkbLineString) return false;
        const auto* interior = geometry->toLineString();
        for (int i = 0; i < interior->getNumPoints(); ++i) {
            const auto x = interior->getX(i);
            const auto y = interior->getY(i);
            if (!std::isfinite(x) || !std::isfinite(y)) return false;
            append_point(line, x, y);
        }
    }
    append_point(line, end->second.longitude, end->second.latitude);
    return line.getNumPoints() >= 2;
}

bool approximate_edge(const OGRFeature& feature) {
    const auto quality = feature.GetFieldAsInteger("QUAPOS");
    return (quality >= 2 && quality <= 9) || quality == 11;
}

} // namespace

void for_each_safety_boundary(GDALDataset& dataset, double safety_contour,
                              const std::function<void(const OGRLineString&, bool dashed)>& emit) {
    auto* edge_layer = dataset.GetLayerByName("Edge");
    auto* node_layer = dataset.GetLayerByName("ConnectedNode");
    if (!edge_layer || !node_layer) return;

    EdgeRoles edges;
    mark_depth_areas(dataset, safety_contour, edges);
    if (edges.empty()) return;
    mark_adjacent_features(dataset, safety_contour, edges);
    std::erase_if(edges, [](const auto& edge) { return !is_supplementary_boundary(edge.second); });
    if (edges.empty()) return;

    const auto nodes = connected_nodes(*node_layer);
    for_each_feature(edge_layer, [&](const OGRFeature& feature) {
        if (edges.contains(feature.GetFieldAsInteger("RCID"))) {
            OGRLineString line;
            if (spatial_edge(feature, nodes, line)) emit(line, approximate_edge(feature));
        }
    });
}

void for_each_approximate_edge(GDALDataset& dataset,
                               const std::function<void(int, const OGRLineString&)>& emit) {
    auto* edge_layer = dataset.GetLayerByName("Edge");
    auto* node_layer = dataset.GetLayerByName("ConnectedNode");
    if (!edge_layer || !node_layer) return;

    std::optional<NodeIndex> nodes;
    for_each_feature(edge_layer, [&](const OGRFeature& feature) {
        if (!approximate_edge(feature)) return;
        if (!nodes) nodes = connected_nodes(*node_layer);
        OGRLineString line;
        if (spatial_edge(feature, *nodes, line)) emit(feature.GetFieldAsInteger("RCID"), line);
    });
}

} // namespace chart
