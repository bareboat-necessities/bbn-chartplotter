/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "terrain/enc_features.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <cpl_error.h>
#include <gdal_priv.h>
#include <ogrsf_frmts.h>

namespace harbor {
namespace {

using Feature = std::unique_ptr<OGRFeature, decltype(&OGRFeature::DestroyFeature)>;
using Geometry = std::unique_ptr<OGRGeometry>;

std::optional<double> numericField(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return std::nullopt;
    }
    const double value = feature.GetFieldAsDouble(index);
    return std::isfinite(value) && std::abs(value) <= 12'000.0 ? std::optional(value) : std::nullopt;
}

int datumCode(const OGRFeature& feature, const char* name) {
    const int index = feature.GetFieldIndex(name);
    return index >= 0 && feature.IsFieldSetAndNotNull(index) ? feature.GetFieldAsInteger(index) : 0;
}

enum class DepthQuality { charted, unknown, reference };

DepthQuality depthQuality(const OGRFeature& feature) {
    const int index = feature.GetFieldIndex("QUASOU");
    if (index < 0 || !feature.IsFieldSetAndNotNull(index)) {
        return DepthQuality::charted;
    }
    auto quality = DepthQuality::charted;
    auto codes = feature.GetFieldAsStringList(index);
    for (; codes && *codes; ++codes) {
        const std::string_view code(*codes);
        if (code == "2" || code == "5") { // Depth unknown or no bottom found at the value shown.
            return DepthQuality::unknown;
        }
        if (code == "3" || code == "4" || code == "7" || code == "8" || code == "9") {
            // A questionable or reported sounding, or a clearance when least depth is unknown.
            quality = DepthQuality::reference;
        }
    }
    return quality;
}

Geometry project(const OGRGeometry& source, OGRCoordinateTransformation& projection) {
    Geometry projected(source.clone());
    if (projected->transform(&projection) != OGRERR_NONE) {
        throw std::runtime_error("Cannot project ENC object into local meters");
    }
    return projected;
}

struct DatumArea {
    int datum;
    Geometry geometry;
    OGREnvelope bounds;
};

class ChartDatums {
public:
    ChartDatums(GDALDataset& dataset, OGRCoordinateTransformation& projection, double offset)
        : elevationOffset_(offset) {
        if (auto* layer = dataset.GetLayerByName("DSID")) {
            layer->ResetReading();
            if (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
                elevationDatum_ = datumCode(*feature, "DSPM_VDAT");
                soundingDatum_ = datumCode(*feature, "DSPM_SDAT");
            }
        }
        if (auto* layer = dataset.GetLayerByName("M_VDAT")) {
            layer->ResetReading();
            while (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
                const int datum = datumCode(*feature, "VERDAT");
                const auto* geometry = feature->GetGeometryRef();
                if (datum > 0 && geometry && !geometry->IsEmpty()) {
                    auto& area = areas_.emplace_back(datum, project(*geometry, projection), OGREnvelope{});
                    area.geometry->getEnvelope(&area.bounds);
                }
            }
        }
    }

    double offsetAt(const OGRPoint& point, int featureDatum) const {
        int datum = featureDatum;
        if (datum <= 0) {
            datum = elevationDatum_;
            for (const auto& area : areas_) {
                if (point.getX() >= area.bounds.MinX && point.getX() <= area.bounds.MaxX &&
                    point.getY() >= area.bounds.MinY && point.getY() <= area.bounds.MaxY &&
                    area.geometry->Intersects(&point)) {
                    datum = area.datum;
                    break;
                }
            }
        }
        if (datum > 0 && datum == soundingDatum_) {
            return 0.0;
        }
        // An offset for the default height datum cannot convert a different datum.
        return datum == elevationDatum_ ? elevationOffset_ : 0.0;
    }

private:
    int elevationDatum_ = 0;
    int soundingDatum_ = 0;
    double elevationOffset_;
    std::vector<DatumArea> areas_;
};

template<class Visit>
void visitPositions(const OGRGeometry& geometry, Visit& visit) {
    if (geometry.IsEmpty()) {
        return;
    }
    switch (wkbFlatten(geometry.getGeometryType())) {
    case wkbPoint:
        visit(*geometry.toPoint());
        break;
    case wkbLineString: {
        const auto* line = geometry.toLineString();
        OGRPoint midpoint;
        line->Value(line->get_Length() * 0.5, &midpoint);
        visit(midpoint);
        break;
    }
    case wkbPolygon: {
        const auto* polygon = geometry.toPolygon();
        OGRPoint position;
        if (OGRGeometryFactory::haveGEOS() && polygon->PointOnSurface(&position) == OGRERR_NONE) {
            visit(position);
        } else if (const auto* ring = polygon->getExteriorRing(); ring && ring->getNumPoints() > 0) {
            ring->getPoint(0, &position);
            visit(position);
        }
        break;
    }
    case wkbMultiPoint:
    case wkbMultiLineString:
    case wkbMultiPolygon:
    case wkbGeometryCollection:
        for (const auto* part : *geometry.toGeometryCollection()) {
            visitPositions(*part, visit);
        }
        break;
    default:
        break;
    }
}

void appendMarker(Mesh& mesh, const OGRPoint& position, double height, double gridMeters,
                  VertexMaterial material) {
    if (!std::isfinite(position.getX()) || !std::isfinite(position.getY()) || !std::isfinite(height)) {
        return;
    }
    if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() - 6) {
        throw std::runtime_error("Too many chart feature vertices");
    }
    const auto x = static_cast<float>(position.getX());
    const auto y = static_cast<float>(height);
    const auto z = static_cast<float>(-position.getY());
    // These are symbols. Flatten them in the source mesh so vertical terrain
    // exaggeration is less visually dominant than the location of the feature.
    const auto radius = static_cast<float>(std::clamp(gridMeters * 0.65, 4.0, 25.0));
    const float halfHeight = radius * 0.13F;
    const auto code = materialCode(material);
    const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
    mesh.vertices.insert(mesh.vertices.end(), {
        {x, y + halfHeight, z, 0.0F, 1.0F, 0.0F, code},
        {x + radius, y, z, 1.0F, 0.0F, 0.0F, code},
        {x, y, z - radius, 0.0F, 0.0F, -1.0F, code},
        {x - radius, y, z, -1.0F, 0.0F, 0.0F, code},
        {x, y, z + radius, 0.0F, 0.0F, 1.0F, code},
        {x, y - halfHeight, z, 0.0F, -1.0F, 0.0F, code},
    });
    for (std::uint32_t i = 0; i < 4; ++i) {
        const auto current = first + 1 + i;
        const auto next = first + 1 + (i + 1) % 4;
        mesh.indices.insert(mesh.indices.end(), {first, current, next, first + 5, next, current});
    }
}

void appendUnknownDepthMarker(Mesh& mesh, const OGRPoint& position, double gridMeters) {
    if (!std::isfinite(position.getX()) || !std::isfinite(position.getY())) {
        return;
    }
    if (mesh.vertices.size() > std::numeric_limits<std::uint32_t>::max() - 8) {
        throw std::runtime_error("Too many chart feature vertices");
    }
    const auto x = static_cast<float>(position.getX());
    const auto z = static_cast<float>(-position.getY());
    // Both crossed bars lie at the waterline. They identify the chart position
    // of a hazard whose top is not located by a usable least depth.
    const auto length = static_cast<float>(std::clamp(gridMeters * 0.65, 4.0, 25.0));
    const float width = length * 0.18F;
    const auto code = materialCode(VertexMaterial::unknownDepthFeature);
    for (const float slope : {1.0F, -1.0F}) {
        const auto first = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertices.insert(mesh.vertices.end(), {
            {x - length - slope * width, 0.0F, z - slope * length + width, 0.0F, 1.0F, 0.0F, code},
            {x + length - slope * width, 0.0F, z + slope * length + width, 0.0F, 1.0F, 0.0F, code},
            {x + length + slope * width, 0.0F, z + slope * length - width, 0.0F, 1.0F, 0.0F, code},
            {x - length + slope * width, 0.0F, z - slope * length - width, 0.0F, 1.0F, 0.0F, code},
        });
        mesh.indices.insert(mesh.indices.end(), {first, first + 1, first + 2, first, first + 2, first + 3});
    }
}

constexpr std::array<std::string_view, 19> marineHazardLayers{
    "OBSTRN", "UWTROC", "WRECKS", "MARCUL", "FSHFAC", "CBLSUB",
    "OFSPLF", "PONTON", "FLODOC", "HULKES", "LITFLT", "LITVES", "OILBAR",
    "BOYCAR", "BOYINB", "BOYISD", "BOYLAT", "BOYSAW", "BOYSPP"
};

// These structures can also be placed inland, beyond reach of a vessel.
constexpr std::array<std::string_view, 13> waterEdgeHazardLayers{
    "PIPSOL", "PILPNT", "MORFAC", "SLCONS", "PYLONS", "DYKCON", "DAMCON", "GATCON",
    "BCNCAR", "BCNISD", "BCNLAT", "BCNSAW", "BCNSPP"
};

bool marineHazardLayer(std::string_view name) {
    return std::ranges::find(marineHazardLayers, name) != marineHazardLayers.end();
}

bool waterEdgeHazardLayer(std::string_view name) {
    return std::ranges::find(waterEdgeHazardLayers, name) != waterEdgeHazardLayers.end();
}

class ChartWater {
public:
    explicit ChartWater(GDALDataset& dataset) {
        for (const auto* name : {"DEPARE", "DRGARE", "UNSARE"}) {
            if (auto* layer = dataset.GetLayerByName(name)) {
                layer->ResetReading();
                while (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
                    const auto* geometry = feature->GetGeometryRef();
                    if (geometry && !geometry->IsEmpty()) {
                        auto& area = areas_.emplace_back(Geometry(geometry->clone()), OGREnvelope{});
                        area.geometry->getEnvelope(&area.bounds);
                    }
                }
            }
        }
    }

    bool touches(const OGRGeometry& geometry) const {
        OGREnvelope bounds;
        geometry.getEnvelope(&bounds);
        return std::ranges::any_of(areas_, [&](const Area& area) {
            return area.bounds.Intersects(bounds) && area.geometry->Intersects(&geometry);
        });
    }

private:
    struct Area {
        Geometry geometry;
        OGREnvelope bounds;
    };
    std::vector<Area> areas_;
};

bool depthUnspecifiedForHazard(const OGRFeature& feature, std::string_view name,
                               const OGRGeometry& geometry, const ChartWater& water) {
    const bool marine = marineHazardLayer(name);
    if (!marine && !waterEdgeHazardLayer(name)) {
        return false;
    }
    const auto waterLevel = datumCode(feature, "WATLEV");
    if (waterLevel == 2 || datumCode(feature, "CONDTN") == 5) {
        return false; // Always dry or planned construction.
    }
    if ((name == "CBLSUB" || name == "PIPSOL") && numericField(feature, "BURDEP").value_or(0.0) > 0.0) {
        return false;
    }
    return marine || waterLevel != 0 || water.touches(geometry);
}

// These DRVAL1/DRVAL2 values describe a feature or route, rather than an
// adjacent depth area which is already used by the terrain mesher.
constexpr std::array<std::string_view, 13> featureDepthLayers{
    "BERTHS", "CBLSUB", "DRYDOC", "DWRTCL", "DWRTPT", "FAIRWY", "FLODOC",
    "GATCON", "PIPSOL", "RCRTCL", "RECTRC", "SWPARE", "TWRTPT"
};

struct FeatureHeight {
    double value;
    VertexMaterial material;
};

void addValue(std::vector<FeatureHeight>& heights, std::optional<double> value,
              VertexMaterial material) {
    if (value && std::ranges::none_of(heights, [&](const FeatureHeight& existing) {
            return existing.material == material && existing.value == *value;
        })) {
        heights.push_back({*value, material});
    }
}

std::vector<FeatureHeight> readHeights(const OGRFeature& feature, std::string_view layerName,
                                       const OGRGeometry& geometry) {
    std::vector<FeatureHeight> values;
    const auto quality = depthQuality(feature);
    const auto addDepth = [&](const char* name, VertexMaterial material) {
        if (const auto depth = numericField(feature, name)) {
            addValue(values, -*depth, material);
        }
    };
    if (quality != DepthQuality::unknown) {
        const bool actual = quality == DepthQuality::charted && datumCode(feature, "CONDTN") != 5;
        addDepth("VALSOU", actual
            ? VertexMaterial::depthFeature : VertexMaterial::depthLimitFeature);
    }
    // Where VALSOU exists, its quality flag does not cancel a separate range.
    // For a gate, berth, or route with DRVAL alone, quality describes that depth.
    const bool usableRange = quality != DepthQuality::unknown || feature.GetFieldIndex("VALSOU") >= 0;
    if (usableRange && std::ranges::find(featureDepthLayers, layerName) != featureDepthLayers.end()) {
        addDepth("DRVAL1", VertexMaterial::depthLimitFeature);
        addDepth("DRVAL2", VertexMaterial::depthLimitFeature);
    }

    auto height = numericField(feature, "HEIGHT");
    if (!height) {
        const auto base = numericField(feature, "ELEVAT");
        const auto length = numericField(feature, "VERLEN");
        if (base && length && *length > 0.0) {
            height = *base + *length;
        } else if (base && layerName != "COALNE" && layerName != "SLOTOP") {
            // A land elevation line is already sampled by the terrain mesher.
            // Keep spot heights visible, including islets too small for the grid.
            const auto type = wkbFlatten(geometry.getGeometryType());
            if (layerName != "LNDELV" || type == wkbPoint || type == wkbMultiPoint) {
                height = base;
            }
        }
    }
    addValue(values, height, VertexMaterial::elevationFeature);

    // Internal tunnel headroom is a dimension, not an above-water clearance.
    if (layerName != "TUNNEL") {
        for (const auto* name : {"VERCLR", "VERCCL", "VERCOP", "VERCSA"}) {
            if (const auto clearance = numericField(feature, name); clearance && *clearance >= 0.0) {
                addValue(values, clearance, VertexMaterial::clearanceFeature);
            }
        }
    }
    return values;
}

bool possibleFeatureLayer(OGRLayer& layer, std::string_view name) {
    if (name == "DSID" || name.starts_with("M_") || name == "SOUNDG") {
        return false;
    }
    // The GDAL definitions expose the attributes even when a layer has no
    // usable values, so skip whole layers with no vertical feature fields.
    const auto* definition = layer.GetLayerDefn();
    for (const auto* field : {"VALSOU", "HEIGHT", "ELEVAT", "VERCLR", "VERCCL", "VERCOP", "VERCSA"}) {
        if (definition->GetFieldIndex(field) >= 0) {
            return true;
        }
    }
    return marineHazardLayer(name) || waterEdgeHazardLayer(name) ||
        std::ranges::find(featureDepthLayers, name) != featureDepthLayers.end();
}

} // namespace

void appendChartFeatures(GDALDataset& dataset, OGRCoordinateTransformation& projection,
                         Mesh& mesh, double gridMeters, double elevationOffsetMeters, std::stop_token stop) {
    const ChartDatums datums(dataset, projection, elevationOffsetMeters);
    const ChartWater water(dataset);
    for (int i = 0; i < dataset.GetLayerCount(); ++i) {
        auto* layer = dataset.GetLayer(i);
        if (!layer) {
            continue;
        }
        const std::string_view name(layer->GetName());
        if (!possibleFeatureLayer(*layer, name)) {
            continue;
        }
        layer->ResetReading();
        CPLErrorReset();
        while (auto feature = Feature(layer->GetNextFeature(), &OGRFeature::DestroyFeature)) {
            if (stop.stop_requested()) {
                throw std::runtime_error("Terrain preparation stopped");
            }
            const auto* geometry = feature->GetGeometryRef();
            if (!geometry || geometry->IsEmpty()) {
                continue;
            }
            const auto heights = readHeights(*feature, name, *geometry);
            const bool knownDepth = std::ranges::any_of(heights, [](const FeatureHeight& height) {
                return height.material == VertexMaterial::depthFeature;
            });
            const bool showUnknown = !knownDepth && depthUnspecifiedForHazard(*feature, name, *geometry, water);
            if (heights.empty() && !showUnknown) {
                continue;
            }
            const auto projected = project(*geometry, projection);
            const int featureDatum = datumCode(*feature, "VERDAT");
            auto addMarkers = [&](const OGRPoint& point) {
                for (const auto& height : heights) {
                    // For cranes an explicit VERDAT describes clearance only.
                    const int datum = name == "CRANES" && height.material != VertexMaterial::clearanceFeature
                        ? 0 : featureDatum;
                    const bool waterDepth = height.material == VertexMaterial::depthFeature ||
                                            height.material == VertexMaterial::depthLimitFeature;
                    const double offset = waterDepth
                        ? 0.0 : datums.offsetAt(point, datum);
                    appendMarker(mesh, point, height.value + offset, gridMeters, height.material);
                }
                if (showUnknown) {
                    appendUnknownDepthMarker(mesh, point, gridMeters);
                }
            };
            visitPositions(*projected, addMarkers);
        }
        if (CPLGetLastErrorType() >= CE_Failure) {
            throw std::runtime_error(std::string("Cannot read ENC feature layer ") + layer->GetName() +
                                     ": " + CPLGetLastErrorMsg());
        }
    }
}

} // namespace harbor
