/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/chart1_scene.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/portrayal_bundle.hpp"

#include <geos_c.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <memory>
#include <stdexcept>

namespace chart {
namespace {

class GeometryEngine {
public:
    GeometryEngine() : context(GEOS_init_r()) {
        if (!context) {
            throw std::runtime_error("Cannot initialize Chart 1 geometry engine");
        }
    }

    ~GeometryEngine() { GEOS_finish_r(context); }
    GeometryEngine(const GeometryEngine&) = delete;
    GeometryEngine& operator=(const GeometryEngine&) = delete;

    const GEOSContextHandle_t context;
};

struct GeometryDeleter {
    GEOSContextHandle_t context;
    void operator()(GEOSGeometry* geometry) const { GEOSGeom_destroy_r(context, geometry); }
};

using Geometry = std::unique_ptr<GEOSGeometry, GeometryDeleter>;

Geometry checked(GEOSContextHandle_t context, GEOSGeometry* geometry) {
    if (!geometry) {
        throw std::runtime_error("Cannot compose Chart 1 coverage geometry");
    }
    return Geometry(geometry, GeometryDeleter{context});
}

Geometry primitive(GEOSContextHandle_t context, std::span<const ChartVertex> vertices, bool polygon) {
    const auto size = static_cast<unsigned int>(vertices.size());
    const auto* first = vertices.data();
    const auto destroy_sequence = [context](GEOSCoordSequence* sequence) {
        GEOSCoordSeq_destroy_r(context, sequence);
    };
    std::unique_ptr<GEOSCoordSequence, decltype(destroy_sequence)> sequence(
        GEOSCoordSeq_create_r(context, size + polygon, 2), destroy_sequence);
    if (!sequence) {
        throw std::runtime_error("Cannot allocate Chart 1 primitive coordinates");
    }
    for (unsigned int i = 0; i < size + polygon; ++i) {
        const auto& vertex = i == size ? *first : vertices[i];
        if (!GEOSCoordSeq_setXY_r(context, sequence.get(), i, vertex.x, vertex.y)) {
            throw std::runtime_error("Cannot set Chart 1 primitive coordinates");
        }
    }
    if (polygon) {
        auto ring = checked(context, GEOSGeom_createLinearRing_r(context, sequence.release()));
        return checked(context, GEOSGeom_createPolygon_r(context, ring.release(), nullptr, 0));
    }
    return checked(context, GEOSGeom_createLineString_r(context, sequence.release()));
}

Geometry rectangle(GEOSContextHandle_t context, const ChartBounds& bounds) {
    const std::array<ChartVertex, 4> corners{{
        {bounds.min_x, bounds.min_y, 0}, {bounds.max_x, bounds.min_y, 0},
        {bounds.max_x, bounds.max_y, 0}, {bounds.min_x, bounds.max_y, 0}
    }};
    return primitive(context, corners, true);
}

Geometry read_coverage(GEOSContextHandle_t context, const std::vector<std::uint8_t>& bytes) {
    auto geometry = checked(context, GEOSGeomFromWKB_buf_r(context, bytes.data(), bytes.size()));
    if (GEOSisValid_r(context, geometry.get()) != 1) {
        geometry = checked(context, GEOSMakeValid_r(context, geometry.get()));
    }
    return geometry;
}

Geometry cell_coverage(GEOSContextHandle_t context, const EncCellLayout& layout) {
    std::vector<Geometry> data;
    data.reserve(layout.data_coverage.size());
    for (const auto& bytes : layout.data_coverage) {
        data.push_back(read_coverage(context, bytes));
    }

    // Chart 1 panel C–E has a larger, overlapping M_COVR record with no
    // drawable features outside the smaller M_COVR. Keep the footprint that
    // contains the panel itself so it cannot mask its neighbors or the gutters.
    if (data.size() > 1) {
        const auto extent = rectangle(context, layout.geometry_bounds);
        const auto panel = std::ranges::find_if(data, [&](const auto& candidate) {
            return GEOSCovers_r(context, candidate.get(), extent.get()) == 1 &&
                std::ranges::all_of(data, [&](const auto& other) {
                    return &other == &candidate || GEOSCovers_r(context, other.get(), candidate.get()) == 1;
                });
        });
        if (panel != data.end()) {
            auto compact = std::move(*panel);
            data.clear();
            data.push_back(std::move(compact));
        }
    }

    auto coverage = data.empty() ? rectangle(context, layout.geometry_bounds) : std::move(data.front());
    for (std::size_t i = 1; i < data.size(); ++i) {
        coverage = checked(context, GEOSUnion_r(context, coverage.get(), data[i].get()));
    }
    for (const auto& bytes : layout.no_data_coverage) {
        const auto excluded = read_coverage(context, bytes);
        coverage = checked(context, GEOSDifference_r(context, coverage.get(), excluded.get()));
    }
    return coverage;
}

ChartBounds bounds_of(GEOSContextHandle_t context, const GEOSGeometry* geometry) {
    double min_x{}, min_y{}, max_x{}, max_y{};
    if (!GEOSGeom_getXMin_r(context, geometry, &min_x) || !GEOSGeom_getYMin_r(context, geometry, &min_y) ||
        !GEOSGeom_getXMax_r(context, geometry, &max_x) || !GEOSGeom_getYMax_r(context, geometry, &max_y)) {
        throw std::runtime_error("Cannot determine Chart 1 coverage bounds");
    }
    return {static_cast<float>(min_x), static_cast<float>(min_y),
            static_cast<float>(max_x), static_cast<float>(max_y)};
}

ChartVertex vertex_at(GEOSContextHandle_t context, const GEOSCoordSequence* coordinates,
                      unsigned int index, ChartVertex vertex) {
    double x{}, y{};
    if (!GEOSCoordSeq_getXY_r(context, coordinates, index, &x, &y)) {
        throw std::runtime_error("Cannot read clipped Chart 1 coordinates");
    }
    vertex.x = static_cast<float>(x);
    vertex.y = static_cast<float>(y);
    return vertex;
}

void append_lines(GEOSContextHandle_t context, const GEOSGeometry* geometry,
                  ChartVertex source, std::vector<ChartVertex>& output) {
    switch (GEOSGeomTypeId_r(context, geometry)) {
    case GEOS_LINESTRING: {
        const auto* coordinates = GEOSGeom_getCoordSeq_r(context, geometry);
        unsigned int size{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(context, coordinates, &size)) {
            throw std::runtime_error("Cannot read clipped Chart 1 line");
        }
        for (unsigned int i = 1; i < size; ++i) {
            const auto first = vertex_at(context, coordinates, i - 1, source);
            const auto second = vertex_at(context, coordinates, i, source);
            if (first.x != second.x || first.y != second.y) {
                output.push_back(first);
                output.push_back(second);
            }
        }
        break;
    }
    case GEOS_MULTILINESTRING:
    case GEOS_GEOMETRYCOLLECTION:
        for (int i = 0, size = GEOSGetNumGeometries_r(context, geometry); i < size; ++i) {
            append_lines(context, GEOSGetGeometryN_r(context, geometry, i), source, output);
        }
        break;
    default:
        break;
    }
}

void append_triangles(GEOSContextHandle_t context, const GEOSGeometry* geometry,
                      ChartVertex source, std::vector<ChartVertex>& output) {
    switch (GEOSGeomTypeId_r(context, geometry)) {
    case GEOS_POLYGON: {
        if (GEOSisEmpty_r(context, geometry) == 1) {
            return;
        }
        const auto* ring = GEOSGetExteriorRing_r(context, geometry);
        const auto* coordinates = ring ? GEOSGeom_getCoordSeq_r(context, ring) : nullptr;
        unsigned int size{};
        if (!coordinates || !GEOSCoordSeq_getSize_r(context, coordinates, &size)) {
            throw std::runtime_error("Cannot read clipped Chart 1 fill");
        }
        if (size == 4 && GEOSGetNumInteriorRings_r(context, geometry) == 0) {
            for (unsigned int i = 0; i < 3; ++i) {
                output.push_back(vertex_at(context, coordinates, i, source));
            }
        } else {
            const auto triangles = checked(context, GEOSConstrainedDelaunayTriangulation_r(context, geometry));
            append_triangles(context, triangles.get(), source, output);
        }
        break;
    }
    case GEOS_MULTIPOLYGON:
    case GEOS_GEOMETRYCOLLECTION:
        for (int i = 0, size = GEOSGetNumGeometries_r(context, geometry); i < size; ++i) {
            append_triangles(context, GEOSGetGeometryN_r(context, geometry, i), source, output);
        }
        break;
    default:
        break;
    }
}

class CellClipper {
public:
    CellClipper(GEOSContextHandle_t context, const GEOSGeometry* mask)
        : context_(context), mask_(mask),
          prepared_(GEOSPrepare_r(context, mask), PreparedDeleter{context}) {
        if (!prepared_) {
            throw std::runtime_error("Cannot prepare Chart 1 cell mask");
        }
    }

    void clip(EncScene& scene) const {
        scene.triangles = clip_primitives<3>(scene.triangles);
        scene.lines = clip_primitives<2>(scene.lines);
        std::erase_if(scene.points, [&](const auto& point) { return !covers(point); });
        std::erase_if(scene.soundings, [&](const auto& point) { return !covers(point); });
        scene.features = clip_features(scene.features);
    }

private:
    struct PreparedDeleter {
        GEOSContextHandle_t context;
        void operator()(const GEOSPreparedGeometry* shape) const {
            GEOSPreparedGeom_destroy_r(context, shape);
        }
    };

    template <typename Point>
    bool covers(const Point& point) const {
        const auto geometry = checked(context_, GEOSGeom_createPointFromXY_r(context_, point.x, point.y));
        return GEOSPreparedCovers_r(context_, prepared_.get(), geometry.get()) == 1;
    }

    std::vector<FeatureInfo> clip_features(std::vector<FeatureInfo>& features) const {
        std::vector<FeatureInfo> result;
        result.reserve(features.size());
        const auto destroy = [context = context_](GEOSWKBWriter* writer) {
            GEOSWKBWriter_destroy_r(context, writer);
        };
        std::unique_ptr<GEOSWKBWriter, decltype(destroy)> writer(GEOSWKBWriter_create_r(context_), destroy);
        if (!writer) {
            throw std::runtime_error("Cannot allocate chart feature geometry writer");
        }
        GEOSWKBWriter_setByteOrder_r(context_, writer.get(), GEOS_WKB_NDR);
        GEOSWKBWriter_setOutputDimension_r(context_, writer.get(), 3);
        for (auto& feature : features) {
            Geometry shape(GEOSGeomFromWKB_buf_r(context_, feature.geometry.data(), feature.geometry.size()),
                           GeometryDeleter{context_});
            if (!shape) {
                continue;
            }
            if (GEOSPreparedCovers_r(context_, prepared_.get(), shape.get()) == 1) {
                result.push_back(std::move(feature));
                continue;
            }
            if (GEOSPreparedIntersects_r(context_, prepared_.get(), shape.get()) == 1) {
                Geometry clipped(GEOSIntersection_r(context_, mask_, shape.get()), GeometryDeleter{context_});
                if (!clipped || GEOSisEmpty_r(context_, clipped.get()) != 0) {
                    continue;
                }
                std::size_t size{};
                const auto release = [context = context_](unsigned char* bytes) { GEOSFree_r(context, bytes); };
                std::unique_ptr<unsigned char, decltype(release)> bytes(
                    GEOSWKBWriter_write_r(context_, writer.get(), clipped.get(), &size), release);
                if (bytes) {
                    feature.bounds = bounds_of(context_, clipped.get());
                    feature.geometry.assign(bytes.get(), bytes.get() + size);
                    result.push_back(std::move(feature));
                }
            }
        }
        return result;
    }

    template <std::size_t Size>
    std::vector<ChartVertex> clip_primitives(std::span<const ChartVertex> vertices) const {
        std::vector<ChartVertex> result;
        result.reserve(vertices.size());
        for (std::size_t i = 0; i < vertices.size(); i += Size) {
            const auto part = vertices.subspan(i, Size);
            const auto shape = primitive(context_, part, Size == 3);
            if (GEOSPreparedCovers_r(context_, prepared_.get(), shape.get()) == 1) {
                result.insert(result.end(), part.begin(), part.end());
            } else if (GEOSPreparedIntersects_r(context_, prepared_.get(), shape.get()) == 1) {
                const auto clipped = checked(context_, GEOSIntersection_r(context_, mask_, shape.get()));
                const auto append = Size == 3 ? append_triangles : append_lines;
                append(context_, clipped.get(), part.front(), result);
            }
        }
        return result;
    }

    GEOSContextHandle_t context_;
    const GEOSGeometry* mask_;
    std::unique_ptr<const GEOSPreparedGeometry, PreparedDeleter> prepared_;
};

template <typename T>
void append(std::vector<T>& target, std::vector<T>& source) {
    target.insert(target.end(), std::make_move_iterator(source.begin()), std::make_move_iterator(source.end()));
}

} // namespace

EncScene read_chart1(std::span<const std::filesystem::path> cells, const Chart1Patterns* patterns,
                     const PortrayalSettings& settings) {
    if (cells.empty()) {
        throw std::invalid_argument("Chart 1 has no cells to compose");
    }
    const GeometryEngine engine;
    const auto context = engine.context;
    EncCellLayout layout;
    std::vector<EncScene> scenes;
    std::vector<Geometry> coverage;
    scenes.reserve(cells.size());
    coverage.reserve(cells.size());
    for (const auto& cell : cells) {
        auto& scene = scenes.emplace_back(read_enc(cell, &layout, patterns, settings));
        coverage.push_back(cell_coverage(context, layout));
        if (scenes.size() > 1) {
            // At the overview scale these dense detail labels would overlap at
            // fixed display size. Enlarge them with the chart up to native scale.
            const auto units = -static_cast<float>(layout.metres_per_mm) / portrayal_pixels_per_mm;
            for (auto& point : scene.points) {
                point.world_units_per_pixel = units;
            }
            for (auto& sounding : scene.soundings) {
                sounding.world_units_per_pixel = units;
            }
        }
    }

    // Walk from detail to overview. Once a detailed panel claims an area, the
    // lower-priority geometry (including symbol and sounding anchors) is clipped.
    auto claimed = checked(context, GEOSGeom_createEmptyPolygon_r(context));
    for (auto i = scenes.size(); i-- > 0;) {
        const auto visible = checked(context, GEOSDifference_r(context, coverage[i].get(), claimed.get()));
        CellClipper(context, visible.get()).clip(scenes[i]);
        claimed = checked(context, GEOSUnion_r(context, claimed.get(), coverage[i].get()));
    }

    EncScene chart;
    chart.bounds = bounds_of(context, claimed.get());
    chart.origin = *layout.origin;
    for (auto& scene : scenes) {
        append(chart.triangles, scene.triangles);
        append(chart.lines, scene.lines);
        append(chart.points, scene.points);
        append(chart.soundings, scene.soundings);
        append(chart.features, scene.features);
    }
    return chart;
}

} // namespace chart
