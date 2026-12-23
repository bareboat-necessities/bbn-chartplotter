/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "portrayal/osea_water.hpp"
#include "platform/files.hpp"
#include "enc/catalogue.hpp"
#include "enc/feature_model.hpp"
#include "enc/catalogue_mark_spool.hpp"
#include "enc/coverage_spool.hpp"
#include "enc/enc_signals.hpp"
#include "enc/enc_text.hpp"
#include "enc/light_stroke.hpp"
#include "portrayal/chart1_patterns.hpp"
#include "portrayal/enc.hpp"
#include "portrayal/portrayal.hpp"
#include "portrayal/portrayal_bundle.hpp"

#include <gdal_priv.h>
#include <geos_c.h>
#include <glib.h>
#include <ogrsf_frmts.h>

#include <algorithm>
#include <array>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <numbers>
#include <numeric>
#include <optional>
#include <set>
#include <stdexcept>
#include <syncstream>
#include <tuple>

namespace chart {
namespace {

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("ENC preprocessing canceled");
    }
}

constexpr double radians = std::numbers::pi / 180;

PortrayalAtlas openAtlas(const std::filesystem::path& directory, const std::filesystem::path& catalogue,
                         bool offline, ChartPalette palette, std::stop_token stop) {
    try {
        return load_portrayal_atlas(directory, catalogue, true, palette);
    } catch (const std::runtime_error&) {
        if (offline || !catalogue.empty()) throw;
    }
    checkStop(stop);
    auto temporary = (directory / ".catalogue-XXXXXX").string();
    if (!chart::platform::mkdtemp(temporary.data())) throw std::runtime_error("Cannot create IHO catalogue staging directory");
    const auto cleanup = [](const std::string* path) {
        std::error_code error;
        std::filesystem::remove_all(*path, error);
    };
    const std::unique_ptr<const std::string, decltype(cleanup)> staging(&temporary, cleanup);
    const auto candidate = std::filesystem::path(*staging) / "bundle.zip";
    download_official_portrayal_bundle(candidate, stop);
    checkStop(stop);
    auto atlas = load_portrayal_atlas(directory, candidate, true, palette);
    const auto destination = directory / "Signed101_PC_2.1.0.zip";
    std::filesystem::rename(candidate, destination);
    atlas.catalogue = destination;
    return atlas;
}

// Takes the atlas pixels. Portrayal reads only the symbol positions and colors.
std::shared_ptr<const SymbolAtlas> symbolAtlas(PortrayalAtlas& atlas, bool retainPixels) {
    // The verified atlas stays on disk. A preparation lane only uses the
    // layout, tokens and surface classes after the atlas has been built.
    if (!retainPixels) std::vector<std::uint8_t>().swap(atlas.image.rgba);
    using enum SymbolAtlas::PointDetail;
    constexpr std::pair<std::string_view, SymbolAtlas::PointDetail> details[]{
        {"OSMPEAK", elevation}, {"MORFAC03", shoreline}, {"PILPNT02", shoreline},
        {"WRECKS01", hazard}, {"WRECKS04", hazard}, {"WRECKS05", hazard},
        {"OBSTRN01", hazard}, {"OBSTRN03", hazard},
    };
    std::vector<SymbolAtlas::DetailSymbol> identifiers;
    for (const auto& [name, detail] : details) {
        if (const auto symbol = atlas.symbols.find(std::string(name)); symbol != atlas.symbols.end()) {
            identifiers.push_back({symbol->second.u0, symbol->second.v0, detail});
        }
    }
    SymbolAtlas result{
        std::move(atlas.image.rgba), atlas.image.width, atlas.image.height, atlas.colors.color("NODTA"),
        paletteTokenColors(atlas.colors), atlas.layout_digest, std::move(identifiers)};
    if (atlas.prepared) {
        const auto tokens = PaletteColors::tokens(atlas.prepared->stylesheets.at(std::string(palette_name(ChartPalette::day))));
        using Surface = SymbolAtlas::Surface;
        // The community profile reuses the catalogue's incompletely surveyed
        // area lattice and glyph. Its blue ink is distinct from depth bands.
        const auto definitions = chart1_definitions(*atlas.prepared);
        if (const auto fill = definitions->fills.find("PRTSUR01"); fill != definitions->fills.end()) {
            const auto& spec = fill->second;
            const auto& glyph = atlas.symbols.at(spec.glyph);
            const auto water = atlas.palette == ChartPalette::day ? color(189, 223, 242) :
                               atlas.palette == ChartPalette::dusk ? color(56, 95, 117) : color(24, 48, 63);
            const auto ink = atlas.palette == ChartPalette::day ? color(108, 163, 197) :
                             atlas.palette == ChartPalette::dusk ? color(36, 66, 89) : color(12, 30, 45);
            result.palette[communityWaterPaletteIndex] = water;
            for (unsigned i = 1; i < oseaDepthNames.size(); ++i) {
                auto& depth = result.palette[oseaDepthFirst + i];
                depth = oseaWaterTint(depth, water);
            }
            result.surfaces[communityWaterPaletteIndex] = Surface::water;
            result.waterPattern = {
                {glyph.u0, glyph.v0, glyph.u1, glyph.v1}, {glyph.width, glyph.height},
                {static_cast<float>(spec.repeat_x * portrayal_pixels_per_mm),
                 static_cast<float>(spec.repeat_y * portrayal_pixels_per_mm)},
                // The catalogue uses northing while glyph rows run south.
                static_cast<float>(-spec.stagger_x * portrayal_pixels_per_mm), ink};
        }
        for (unsigned i = 0; i < oseaDepthNames.size(); ++i) {
            result.surfaces[oseaDepthFirst + i] = i == 0 ? Surface::drying : Surface::water;
        }
        for (const auto* name : {"LANDA", "LANDF", "DEPIT", "DEPVS", "DEPMS", "DEPMD", "DEPDW"}) {
            if (const auto token = tokens.color(name)) {
                const std::string_view key(name);
                result.surfaces[(token >> 16) & 255U] = key.starts_with("LAN") ? Surface::land :
                    key == "DEPIT" ? Surface::drying : Surface::water;
            }
        }
    }
    return std::make_shared<const SymbolAtlas>(std::move(result));
}

class Tiles {
public:
    Tiles(Chart& chart, EncOrigin origin, std::stop_token stop,
          const std::filesystem::path& stagingDirectory, const TileSink& sink, std::size_t extraBytes)
        : chart_(chart), origin_(mercator(origin.longitude, origin.latitude)),
          stretch_(1 / std::cos(std::clamp(origin.latitude, -maximumLatitude, maximumLatitude) * radians)),
          size_(std::clamp(512 * metresPerDisplayPixel * stretch_ * chart.compilationScale, 1024., 128000.)),
          stop_(stop), sink_(sink), spool_(stagingDirectory, false, extraBytes) {}

    [[nodiscard]] Point world(double x, double y) const {
        return {origin_.x + x * stretch_, origin_.y + y * stretch_};
    }

    [[nodiscard]] double coverageBlockSize() const { return 8 * size_; }

    void triangle(const std::array<Vertex, 3>& vertices, std::uint32_t order, ChartLayer layer,
                  float maxScale, bool reliefArea = false, std::uint32_t sourceRecord = 0,
                  const VisibilityMetadata& visibility = {}, const VisibilityController& controller = {}) {
        checkStop(stop_);
        const Point anchor = world(vertices[0].x, vertices[0].y);
        auto& batch = tile(anchor, order, cutoff(maxScale, visibility), layer, SoundingUnit::any, vertices.size());
        const auto first = static_cast<std::uint32_t>(batch.vertices.size());
        for (auto vertex : vertices) {
            const auto position = world(vertex.x, vertex.y);
            batch.bounds.include(position);
            if (isDisplayFigure(vertex)) {
                // The figure covers this area at its full size. A smaller one
                // on a wider view stays within the symbol culling margin.
                const auto extent = static_cast<double>(std::abs(vertex.offsetScale));
                batch.bounds.include({position.x + vertex.offsetX * extent, position.y + vertex.offsetY * extent});
            }
            vertex.x = static_cast<float>(position.x - batch.origin.x);
            vertex.y = static_cast<float>(position.y - batch.origin.y);
            batch.vertices.push_back(vertex);
        }
        if (reliefArea) batch.markRelief(ReliefKind::area, first);
        batch.markFeature(sourceRecord, first);
        if (visibility.feature && visibility.dependentGeometry) {
            const VisibilityController projected{world(controller.anchor.x, controller.anchor.y),
                                                 controller.visibility, controller.support};
            batch.markLayout({0, first, static_cast<std::uint32_t>(vertices.size()), 0,
                              LayoutKind::geometry, false, visibility},
                             controller.visibility.feature ? &projected : nullptr);
        }
    }

    void geometry(const std::array<Vertex, 3>& vertices, ChartLayer layer, float maxScale,
                  bool reliefArea = false, std::uint32_t sourceRecord = 0,
                  const VisibilityMetadata& visibility = {}, const VisibilityController& controller = {}) {
        const auto color = vertices.front().rgba;
        const bool uniform = std::ranges::all_of(vertices, [=](const Vertex& vertex) {
            return vertex.rgba == color;
        });
        // The catalogue scene flattens backgrounds, fills, and strokes in
        // paint order. A large triangle can overlap several spatial tiles.
        // Only reorder an uninterrupted run of identical solid colors.
        if (!uniform || color != geometryColor_) {
            ++paintOrder_;
        }
        geometryColor_ = uniform ? std::optional{color} : std::nullopt;
        triangle(vertices, paintOrder_, layer, maxScale, reliefArea, sourceRecord, visibility, controller);
    }

    // A catalogue pen is specified at compilation scale. Keep its centreline
    // in map space and bound its half-width in logical pixels when overzoomed.
    // This uses the same negative scale convention as size-limited symbols.
    void stroke(std::span<const ChartVertex, 6> quad) {
        const auto& a = quad[0];
        const auto& b = quad[1];
        const auto& c = quad[2];
        const auto& d = quad[5];
        const auto nx = (a.x - b.x) * 0.5F;
        const auto ny = (a.y - b.y) * 0.5F;
        const auto radius = std::hypot(nx, ny);
        if (!(radius > 0)) return;
        constexpr float maxRadius = 0.75F;
        const auto projected = -static_cast<float>(radius * stretch_) / maxRadius;
        const auto corner = [&](const ChartVertex& p, const ChartVertex& q, float side) {
            return Vertex{std::midpoint(p.x, q.x), std::midpoint(p.y, q.y),
                          side * nx, side * ny, a.color, -1, 0, projected};
        };
        const auto first = corner(a, b, maxRadius / radius);
        const auto second = corner(a, b, -maxRadius / radius);
        const auto third = corner(c, d, maxRadius / radius);
        const auto fourth = corner(c, d, -maxRadius / radius);
        geometry({first, second, third}, ChartLayer::contours, a.max_scale, false, a.source_record);
        geometry({second, third, fourth}, ChartLayer::contours, a.max_scale, false, a.source_record);
    }

    void light(std::span<const ChartVertex, 6> quad, const VisibilityMetadata& visibility,
               const VisibilityController& controller, const std::optional<Point>& displayAnchor) {
        const auto fullSize = chart_.compilationScale / (1000.0 * portrayal_pixels_per_mm) * stretch_;
        const auto vertices = displayAnchor ? lightFigure(quad, *displayAnchor, fullSize) : lightStroke(quad, stretch_);
        for (const auto first : {0, 3}) {
            geometry({vertices[first], vertices[first + 1], vertices[first + 2]},
                     quad[0].layer, quad[0].max_scale, false, quad[0].source_record, visibility, controller);
        }
    }

    void line(const ChartVertex& a, const ChartVertex& b) {
        const auto length = std::hypot(b.x - a.x, b.y - a.y);
        if (!(length > 0)) {
            return;
        }
        const auto nx = (a.y - b.y) / (2 * length);
        const auto ny = (b.x - a.x) / (2 * length);
        const Vertex first{a.x, a.y, nx, ny, a.color};
        const Vertex second{a.x, a.y, -nx, -ny, a.color};
        const Vertex third{b.x, b.y, nx, ny, b.color};
        const Vertex fourth{b.x, b.y, -nx, -ny, b.color};
        geometry({first, second, third}, ChartLayer::contours, a.max_scale, false, a.source_record);
        geometry({third, second, fourth}, ChartLayer::contours, a.max_scale, false, a.source_record);
    }

    void symbol(const SymbolInstance& symbol, std::optional<ReliefKind> relief) {
        checkStop(stop_);
        const auto position = world(symbol.x, symbol.y);
        const bool clipped = symbol.clip_triangle != SymbolClipTriangle{};
        // Hazard backplates are shared by all units. Paint depth glyphs above
        // them even when they occupy a different tile from the backplate.
        constexpr auto lastOrder = std::numeric_limits<std::uint32_t>::max();
        const bool depthAnnotation = symbol.layer == ChartLayer::symbols && symbol.soundingUnit != SoundingUnit::any;
        auto& batch = tile(position, depthAnnotation ? lastOrder : lastOrder - 1,
                           cutoff(symbol.max_scale, symbol.visibility), symbol.layer, symbol.soundingUnit, clipped ? 3 : 6);
        const auto first = static_cast<std::uint32_t>(batch.vertices.size());
        const auto localX = static_cast<float>(position.x - batch.origin.x);
        const auto localY = static_cast<float>(position.y - batch.origin.y);
        const auto cosine = std::cos(symbol.rotation);
        const auto sine = std::sin(symbol.rotation);
        const auto scale = static_cast<float>(symbol.world_units_per_pixel * stretch_);
        const auto add = [&](float u, float v) {
            const auto x = u * symbol.width - symbol.anchor_x;
            const auto y = v * symbol.height - symbol.anchor_y;
            const auto dx = cosine * x - sine * y;
            const auto dy = -(sine * x + cosine * y);
            batch.bounds.include(position);
            // World-size marks can extend beyond the fixed-pixel culling margin.
            if (scale != 0) {
                batch.bounds.include({position.x + dx * std::abs(scale),
                                      position.y + dy * std::abs(scale)});
            }
            batch.vertices.push_back({localX, localY, dx, dy, color(255, 255, 255),
                std::lerp(symbol.u0, symbol.u1, u), std::lerp(symbol.v0, symbol.v1, v), scale});
        };
        if (clipped) {
            for (std::size_t i = 0; i < symbol.clip_triangle.size(); i += 2) {
                add(symbol.clip_triangle[i] / static_cast<float>(symbol_clip_extent),
                    symbol.clip_triangle[i + 1] / static_cast<float>(symbol_clip_extent));
            }
        } else {
            add(0, 0);
            add(1, 0);
            add(0, 1);
            add(0, 1);
            add(1, 0);
            add(1, 1);
        }
        if (relief) batch.markRelief(*relief, first);
        batch.markFeature(symbol.source_record, first, symbol.sounding_depth);
        if (symbol.layout_group != 0) {
            batch.markLayout({symbol.layout_group, first,
                static_cast<std::uint32_t>(batch.vertices.size()) - first,
                symbol.layout_rank, symbol.layout_kind, symbol.layout_movable, symbol.visibility});
        }
    }

    void publish(ChartBounds bounds) {
        chart_.bounds.include(world(bounds.min_x, bounds.min_y));
        chart_.bounds.include(world(bounds.max_x, bounds.max_y));
        flush();
        if (!spilledTile_) throw std::runtime_error("The ENC cell has no drawable catalogue features");
        spool_.replay(sink_, stop_);
    }

private:
    using Key = std::tuple<std::uint32_t, float, ChartLayer, SoundingUnit, std::int64_t, std::int64_t>;
    using Batches = std::map<Key, Tile>;
    static constexpr std::size_t maxChunkVertices = 6144;
    static constexpr std::size_t maxPendingVertices = 8 * maxChunkVertices;
    static constexpr std::size_t maxPendingTiles = 128;

    [[nodiscard]] static float cutoff(float legacyLimit, const VisibilityMetadata& visibility) {
        const auto source = visibility.ruleOverridesSource ? 0 : visibility.sourceScale;
        const auto rule = visibility.ruleScale;
        const auto strictLimit = source && rule ? std::min(source, rule) : std::max(source, rule);
        const auto denominator = strictLimit && (legacyLimit <= 0 || legacyLimit >= static_cast<float>(strictLimit))
            ? static_cast<double>(strictLimit) : legacyLimit;
        if (denominator <= 0) return 0;
        // Page rejection must not precede the exact feature-scale comparison.
        const auto ground = denominator * metresPerDisplayPixel;
        const auto scaled = static_cast<float>(ground);
        return scaled < ground ? std::nextafter(scaled, std::numeric_limits<float>::infinity()) : scaled;
    }

    Tile& tile(Point position, std::uint32_t order, float cutoff, ChartLayer layer,
               SoundingUnit unit, std::size_t vertices) {
        const auto x = static_cast<std::int64_t>(std::floor(position.x / size_));
        const auto y = static_cast<std::int64_t>(std::floor(position.y / size_));
        const Key key{order, cutoff, layer, unit, x, y};
        {
            const auto entry = tiles_.find(key);
            if (pendingVertices_ + vertices > maxPendingVertices ||
                (entry == tiles_.end() && tiles_.size() >= maxPendingTiles)) {
                flush();
            } else if (entry != tiles_.end() && entry->second.vertices.size() + vertices > maxChunkVertices) {
                spill(*entry);
                tiles_.erase(entry);
            }
            pendingVertices_ += vertices;
        }
        auto [entry, added] = tiles_.try_emplace(key);
        if (added) {
            entry->second.origin = {x * size_, y * size_};
            entry->second.order = order;
            entry->second.maxMetersPerPixel = cutoff;
            entry->second.layer = layer;
            entry->second.soundingUnit = unit;
        }
        return entry->second;
    }

    void spill(const Batches::value_type& entry) {
        checkStop(stop_);
        const auto& batch = entry.second;
        spool_.append(batch, std::get<4>(entry.first), std::get<5>(entry.first));
        spilledTile_ |= !batch.vertices.empty();
        pendingVertices_ -= batch.vertices.size();
        chart_.bounds.merge(batch.bounds);
    }

    void flush() {
        for (const auto& entry : tiles_) spill(entry);
        tiles_.clear();
    }

    Chart& chart_;
    Point origin_;
    double stretch_;
    double size_;
    std::stop_token stop_;
    TileSink sink_;
    TileSpool spool_;
    bool spilledTile_{};
    std::size_t pendingVertices_{};
    std::uint32_t paintOrder_{};
    std::optional<std::uint32_t> geometryColor_;
    Batches tiles_;
};

struct Coverage {
    struct Deleter {
        GEOSContextHandle_t context;
        void operator()(GEOSGeometry* shape) const { GEOSGeom_destroy_r(context, shape); }
    };
    using Geometry = std::unique_ptr<GEOSGeometry, Deleter>;

    static void triangulate(GEOSContextHandle_t context, const GEOSGeometry* shape, Tiles& tiles, std::uint32_t tint) {
        const auto kind = GEOSGeomTypeId_r(context, shape);
        if (kind == GEOS_POLYGON && GEOSisEmpty_r(context, shape) == 0) {
            const Geometry faces(GEOSConstrainedDelaunayTriangulation_r(context, shape), Deleter{context});
            if (!faces) {
                throw std::runtime_error("Cannot triangulate the ENC coverage");
            }
            for (int i = 0; i < GEOSGetNumGeometries_r(context, faces.get()); ++i) {
                const auto* face = GEOSGetGeometryN_r(context, faces.get(), i);
                const auto* ring = GEOSGetExteriorRing_r(context, face);
                const auto* coords = ring ? GEOSGeom_getCoordSeq_r(context, ring) : nullptr;
                std::array<Vertex, 3> vertices{};
                for (unsigned p = 0; p < vertices.size(); ++p) {
                    double x{}, y{};
                    if (!coords || !GEOSCoordSeq_getXY_r(context, coords, p, &x, &y) ||
                        !std::isfinite(x) || !std::isfinite(y)) {
                        throw std::runtime_error("Invalid coordinate in triangulated ENC coverage");
                    }
                    vertices[p] = {static_cast<float>(x), static_cast<float>(y), 0, 0, tint};
                }
                tiles.triangle(vertices, coverageTileOrder, ChartLayer::coverage, 0, true);
            }
        } else if (kind == GEOS_MULTIPOLYGON || kind == GEOS_GEOMETRYCOLLECTION) {
            for (int i = 0; i < GEOSGetNumGeometries_r(context, shape); ++i) {
                triangulate(context, GEOSGetGeometryN_r(context, shape, i), tiles, tint);
            }
        }
    }
};

void addFogLabels(EncScene& scene) {
    std::vector<EncPoint> labels;
    for (const auto& point : scene.points) {
        if (point.acronym != "FOGSIG") {
            continue;
        }
        const auto description = encFogSignalCode(point.attributes);
        if (description.empty()) {
            continue;
        }
        EncPoint label{point.x, point.y, "NEWOBJ", {}};
        label.source_record = point.source_record;
        label.native_s101 = point.native_s101;
        if (point.sourceOrder != 0) label.sourceOrder = point.sourceOrder + CatalogueMarkSpool::fogOrderOffset;
        std::string escaped;
        for (const auto character : description) {
            if (character == '\'') {
                escaped += '\'';
            }
            escaped += character;
        }
        label.attributes.emplace_back("SYMINS", "TX('" + escaped + "',3,2,2,'15109',1,1,CHBLK,23)");
        label.attributes.emplace_back("S101_TEXT", "1");
        label.attributes.emplace_back("ENC_PLACE_CLASS", "FOGSIG");
        const auto parent = classifyPointVisibility(point, scene.compilation_scale, scene.usage_band, scene.inland);
        label.attributes.emplace_back("PORTRAYAL_PARENT_FEATURE", std::to_string(parent.feature));
        if (auto limit = std::ranges::find(point.attributes, "SCAMIN", &std::pair<std::string, std::string>::first);
            limit != point.attributes.end()) {
            label.attributes.push_back(*limit);
        }
        labels.push_back(std::move(label));
    }
    scene.points.insert(scene.points.end(), std::make_move_iterator(labels.begin()),
                        std::make_move_iterator(labels.end()));
}

struct ReliefAnchor {
    bool geographic{};
    bool otherText{};
    bool buoy{};
    bool beacon{};
    bool light{};
    bool structure{};
    unsigned topmarkSupports{};
    bool bodyMarked{};
    bool topmarkMarked{};

    // A light on a landmark or building that floats on nothing and stands on no beacon.
    [[nodiscard]] bool lighthouse() const { return light && structure && !buoy && !beacon; }
};

std::map<std::pair<float, float>, ReliefAnchor> reliefAnchors(const EncScene& scene) {
    std::map<std::pair<float, float>, ReliefAnchor> anchors;
    for (const auto& point : scene.points) {
        if (point.motif) continue;
        const auto field = [&](std::string_view name) -> std::string_view {
            const auto found = std::ranges::find(point.attributes, name,
                                                 &std::pair<std::string, std::string>::first);
            return found == point.attributes.end() ? std::string_view{} : std::string_view{found->second};
        };
        const auto placeClass = field("ENC_PLACE_CLASS");
        const bool geographic = placeClass.empty()
            ? reliefGeographicClass(point.acronym) && (!field("OBJNAM").empty() || !field("NOBJNM").empty())
            : reliefGeographicClass(placeClass) && !field("ENC_PLACE_NAME").empty();
        auto& anchor = anchors[{point.x, point.y}];
        anchor.geographic |= geographic;
        // The shared portrayal returns flattened sprites. If unlike text
        // sources share an anchor, omit the label rather than show an aid code.
        anchor.otherText |= !geographic;
        const bool buoy = point.acronym.starts_with("BOY") || point.acronym == "LITFLT" ||
                          point.acronym == "LITVES" || (point.acronym == "MORFAC" && field("CATMOR") == "7");
        const bool beacon = point.acronym.starts_with("BCN");
        anchor.buoy |= buoy;
        anchor.beacon |= beacon;
        anchor.light |= point.acronym == "LIGHTS";
        anchor.structure |= point.acronym == "LNDMRK" || point.acronym == "BUISGL";
        anchor.topmarkSupports += buoy || beacon;
    }
    return anchors;
}

} // namespace

struct CatalogueCompiler::Impl {
    Impl(const std::filesystem::path& directory, const std::filesystem::path& catalogue,
         bool offline, ChartPalette palette, std::stop_token stop, bool retainPixels)
        : engine(openAtlas(directory / "portrayal", catalogue, offline, palette, stop)),
          pixels(symbolAtlas(engine, retainPixels)) {
        // Compile with palette tokens. The renderer shows them in the current palette.
        if (!engine.prepared) throw std::runtime_error("The IHO portrayal atlas has no prepared catalogue");
        const auto& day = engine.prepared->stylesheets.at(std::string(palette_name(ChartPalette::day)));
        engine.colors = PaletteColors::tokens(day);
        for (const auto& [name, symbol] : engine.symbols) {
            if (name.starts_with("$G_") || name.starts_with("$M_")) labels.emplace(symbol.u0, symbol.v0);
            if (name.starts_with("BOY") || name.starts_with("LITFLT") || name.starts_with("LITVES")) {
                buoyBodies.emplace(symbol.u0, symbol.v0);
            }
            if (name.starts_with("TOPMAR")) topmarks.emplace(symbol.u0, symbol.v0);
            if (name.starts_with("LIGHTS") || name.starts_with("LITDEF")) lightFlares.emplace(symbol.u0, symbol.v0);
        }
        for (unsigned i = 0; i < pixels->surfaces.size(); ++i) {
            if (pixels->surfaces[i] != SymbolAtlas::Surface::unknown) reliefFills.insert(paletteToken(i));
        }
    }

    void geometry(Tiles& tiles, std::span<const ChartVertex> vertices,
                  const VisibilityMetadata& visibility = {}, const VisibilityController& controller = {}) const {
        for (std::size_t i = 0; i + 2 < vertices.size(); i += 3) {
            const auto vertex = [&](std::size_t j) {
                const auto& point = vertices[i + j];
                return Vertex{point.x, point.y, 0, 0, point.color};
            };
            const std::array triangle{vertex(0), vertex(1), vertex(2)};
            // Keep the ordinary land and water background where relief has gaps.
            const auto layer = vertices[i].layer;
            const bool reliefArea = layer == ChartLayer::areas && std::ranges::all_of(triangle, [&](const auto& point) {
                return reliefFills.contains(point.rgba);
            });
            tiles.geometry(triangle, layer, vertices[i].max_scale, reliefArea, vertices[i].source_record,
                           visibility, controller);
        }
    }

    void symbols(std::span<SymbolInstance> marks, std::map<std::pair<float, float>, ReliefAnchor>& anchors,
                 std::uint32_t compilationScale, const NativePortrayalOptions& portrayal,
                 const std::function<void(const SymbolInstance&, std::optional<ReliefKind>)>& emit) const {
        for (auto& symbol : marks) {
            const auto glyph = std::pair{symbol.u0, symbol.v0};
            const bool text = labels.contains(glyph);
            if (portrayal.labelScale != 100 && text) {
                if (portrayal.labelScale == 0) continue;
                const auto original = symbol.max_scale > 0 ? symbol.max_scale : static_cast<float>(compilationScale);
                symbol.max_scale = original * (static_cast<float>(portrayal.labelScale) / 100.0F);
            }
            std::optional<ReliefKind> relief;
            if (const auto anchor = anchors.find({symbol.x, symbol.y});
                symbol.layer == ChartLayer::symbols && anchor != anchors.end()) {
                auto& candidate = anchor->second;
                if (text && candidate.geographic && !candidate.otherText) {
                    relief = ReliefKind::geographicLabel;
                } else if (candidate.buoy && !candidate.bodyMarked && buoyBodies.contains(glyph)) {
                    candidate.bodyMarked = true;
                    relief = ReliefKind::buoy;
                } else if (candidate.buoy && candidate.topmarkSupports == 1 && !candidate.topmarkMarked &&
                           topmarks.contains(glyph)) {
                    // Keep an optional topmark only when its support is unambiguous.
                    candidate.topmarkMarked = true;
                    relief = ReliefKind::buoy;
                } else if (candidate.buoy && !candidate.beacon && lightFlares.contains(glyph)) {
                    relief = ReliefKind::buoy;
                } else if (!text && candidate.lighthouse()) {
                    // The tower or building and its light flares. Sectors and
                    // light descriptions remain with the flat chart.
                    relief = ReliefKind::lighthouse;
                }
            }
            emit(symbol, relief);
        }
    }

    PortrayalAtlas engine;
    std::shared_ptr<const SymbolAtlas> pixels;
    std::set<std::pair<float, float>> labels;
    std::set<std::pair<float, float>> buoyBodies;
    std::set<std::pair<float, float>> topmarks;
    std::set<std::pair<float, float>> lightFlares;
    std::set<std::uint32_t> reliefFills;
};

std::vector<std::uint32_t> paletteTokenColors(const PaletteColors& palette) {
    std::vector<std::uint32_t> colors(paletteTokenCount);
    for (std::uint32_t index = 0; index < colors.size(); ++index) {
        colors[index] = palette.resolve(paletteToken(index));
    }
    for (unsigned i = 0; i < oseaDepthNames.size(); ++i) {
        if (const auto color = palette.color(oseaDepthNames[i])) colors[oseaDepthFirst + i] = color;
    }
    return colors;
}

std::shared_ptr<const SymbolAtlas> loadSymbolAtlas(const std::filesystem::path& cacheDirectory,
                                                   const std::filesystem::path& catalogue, ChartPalette palette) {
    auto engine = load_portrayal_atlas(cacheDirectory / "portrayal", catalogue, true, palette);
    return symbolAtlas(engine, true);
}

int prepareCatalogue(const std::filesystem::path& cacheDirectory, const std::filesystem::path& catalogue,
                     bool offline, std::stop_token stop) {
    const auto directory = cacheDirectory / "portrayal";
    // Release the full day pixel buffer before opening the remaining palettes.
    const bool builtDay = !openAtlas(directory, catalogue, offline, ChartPalette::day, stop).cache_hit;
    checkStop(stop);
    // The archive is local now, so the remaining palettes never download.
    return builtDay + prepare_portrayal_catalogue(directory, catalogue, true);
}

CatalogueCompiler::CatalogueCompiler(const std::filesystem::path& cacheDirectory,
                                     const std::filesystem::path& catalogue, bool offline, ChartPalette palette,
                                     std::stop_token stop, bool retainPixels)
    : impl_(std::make_unique<Impl>(cacheDirectory, catalogue, offline, palette, stop, retainPixels)) {}

CatalogueCompiler::~CatalogueCompiler() = default;

std::shared_ptr<const SymbolAtlas> CatalogueCompiler::atlas() const {
    return impl_->pixels;
}

std::string_view CatalogueCompiler::layoutDigest() const {
    return impl_->engine.layout_digest;
}

Chart CatalogueCompiler::compileStreamed(const std::filesystem::path& base, const PortrayalSettings& settings,
                                         std::stop_token stop, const NativePortrayalOptions& portrayal,
                                         const ChartRecordSource& records, const std::filesystem::path& stagingDirectory,
                                         const TileSink& sink, AreaGeometryCache* areaGeometry,
                                         std::size_t scratchBytes) const {
    checkStop(stop);
    if (!sink) throw std::invalid_argument("Streamed ENC portrayal requires a tile sink");
    auto patterns = read_chart1_patterns(impl_->engine, settings);
    patterns.palette = impl_->engine.colors;
    patterns.symbol_atlas = &impl_->engine;
    patterns.runtimeDepthUnits = true;
    Chart result;
    result.name = base.stem().string();
    result.atlas = atlas();
    EncCellLayout layout;
    std::optional<Tiles> tiles;
    // Retain the bounded projected passes first. Expanded tiles and mark
    // sorting account for most of the scratch output on dense cells.
    // Dense S-57 soundings and symbols spill the mark index repeatedly.
    // Give it a larger share on bulk imports, within the same reservation.
    const bool denseMarks = base.extension() != ".osea" && scratchBytes >= (16ULL << 20);
    const auto vertexBytes = std::min<std::size_t>(scratchBytes / (denseMarks ? 3 : 2), 10ULL << 20);
    const auto markKiB = (scratchBytes - vertexBytes) / ((denseMarks ? 2 : 6) * 1024);
    const auto tileBytes = scratchBytes - vertexBytes - markKiB * 1024;
    CatalogueMarkSpool marks(stagingDirectory, stop, markKiB);
    CoverageSpool coverage(stagingDirectory, stop);
    const ChartOneLabelSink chartOneLabels = [&](const ChartOneLabel& label) { return marks.appendChartOneLabel(label); };
    MappingStats stats{};
    std::size_t pointTriangles{}, pointRuns{}, largestBatch{}, largestRuns{};
    float compilationScale = 0;
    std::uint32_t layoutGroup = 0;
    const EncSceneConsumer consumer{
        .begin = [&](EncOrigin origin, double metresPerMm, unsigned usageBand) {
            result.usageBand = usageBand;
            compilationScale = static_cast<float>(metresPerMm * 1000);
            result.compilationScale = static_cast<std::uint32_t>(
                std::clamp(static_cast<double>(compilationScale), 1.0, 1'000'000'000.0));
            tiles.emplace(result, origin, stop, stagingDirectory, sink, tileBytes);
        },
        .triangles = [&](auto vertices) { impl_->geometry(*tiles, vertices); },
        .strokes = [&](std::span<const ChartVertex> vertices) {
            while (!vertices.empty()) {
                tiles->stroke(vertices.first<6>());
                vertices = vertices.subspan(6);
            }
        },
        .beginLines = [&] {
            marks.forEachBatch(compilationScale, [&](EncScene& batch) {
                checkStop(stop);
                batch.inland = isInlandEnc(records.metadata);
                batch.usage_band = static_cast<std::uint8_t>(result.usageBand);
                if (!settings.chart_one) addFogLabels(batch);
                auto anchors = reliefAnchors(batch);
                std::vector<SymbolInstance> symbols;
                std::vector<std::uint64_t> triangleSources;
                std::vector<std::int64_t> labelIds;
                const ChartOneLabelOutput chartOneOutput{chartOneLabels, labelIds};
                const auto mapping = portray(batch, impl_->engine, symbols, settings, settings.chart_one, true,
                                             &triangleSources, TopmarkResolution::preResolved,
                                             settings.chart_one ? &chartOneOutput : nullptr);
                stats.mapped_points += mapping.mapped_points;
                stats.unsupported_points += mapping.unsupported_points;
                stats.rule_errors += mapping.rule_errors;
                stats.missing_symbols += mapping.missing_symbols;
                stats.sounding_labels += mapping.sounding_labels;
                if (triangleSources.size() != batch.triangles.size() / 3) {
                    throw std::runtime_error("Invalid staged ENC point geometry metadata");
                }
                // Keep equal metadata together through the SQLite spool. Split at
                // source boundaries and cap each record even for unclassified fills.
                std::size_t first{};
                const auto stage = [&](std::size_t end, const VisibilityMetadata& visibility,
                                       const VisibilityController& controller,
                                       const std::optional<Point>& displayAnchor) {
                    while (first < end) {
                        auto last = first + 1;
                        while (last < end && last - first < 256 && triangleSources[first] == triangleSources[last]) ++last;
                        marks.appendLightQuads(triangleSources[first],
                            std::span(batch.triangles).subspan(first * 3, (last - first) * 3), visibility, controller,
                            displayAnchor);
                        first = last;
                    }
                };
                pointTriangles += triangleSources.size();
                pointRuns += batch.pointRuns.size();
                largestBatch = std::max(largestBatch, triangleSources.size());
                largestRuns = std::max(largestRuns, batch.pointRuns.capacity());
                for (const auto& run : batch.pointRuns) {
                    if (run.first < first || run.first > triangleSources.size() ||
                        run.count > triangleSources.size() - run.first) {
                        throw std::runtime_error("Invalid staged light geometry run");
                    }
                    stage(run.first, {}, {}, {});
                    stage(run.first + run.count, run.visibility, run.controller, run.displayAnchor);
                }
                stage(triangleSources.size(), {}, {}, {});
                batch.triangles.clear();
                batch.pointRuns.clear();
                std::uint32_t maximumGroup = 0;
                for (auto& symbol : symbols) {
                    if (!symbol.layout_group) continue;
                    maximumGroup = std::max(maximumGroup, symbol.layout_group);
                    if (symbol.layout_group > std::numeric_limits<std::uint32_t>::max() - layoutGroup) {
                        throw std::runtime_error("Too many ENC annotation groups");
                    }
                    symbol.layout_group += layoutGroup;
                }
                layoutGroup += maximumGroup;
                impl_->symbols(symbols, anchors, result.compilationScale, portrayal,
                               [&](const auto& symbol, auto relief) {
                                   const auto id = labelIds.empty() ? 0 : labelIds[&symbol - symbols.data()];
                                   marks.appendSymbol(symbol, relief, id);
                               });
            }, stop);
            if (settings.chart_one) marks.placeChartOneLabels(compilationScale, stop);
            marks.replayLightQuads([&](auto quad, const auto& visibility, const auto& controller, const auto& anchor) {
                if (settings.chart_one) impl_->geometry(*tiles, quad, visibility, controller);
                else tiles->light(quad, visibility, controller, anchor);
            }, stop);
        },
        .lines = [&](auto vertices) {
            for (std::size_t i = 0; i + 1 < vertices.size(); i += 2) tiles->line(vertices[i], vertices[i + 1]);
        },
        .point = [&](EncPoint point) { marks.append(std::move(point)); },
        .sounding = [&](Sounding sounding) { marks.append(sounding); },
        .coverage = [&](bool included, auto geometry) { coverage.add(included, geometry); },
        .deferredPoint = [&](EncPoint point) { marks.append(std::move(point), true); },
        .vertexBufferBytes = vertexBytes,
    };
    const auto scene = read_enc_streamed(base, &layout, &patterns, settings, records, stagingDirectory, consumer, stop, areaGeometry);
    if (!tiles) throw std::runtime_error("The catalogue compiler did not establish an ENC projection");
    result.rejected = scene.rejected;
    result.safetyPortrayal = layout.safety;
    const auto tint = impl_->engine.colors.color("NODTA");
    coverage.replay(tiles->coverageBlockSize(), [&](auto context, const auto* shape) {
        Coverage::triangulate(context, shape, *tiles, tint);
    });
    marks.replaySymbols([&](const auto& symbol, auto relief) { tiles->symbol(symbol, relief); }, stop);
    tiles->publish(scene.bounds);
    std::osyncstream(std::clog) << result.name << ": S-101 mapped " << stats.mapped_points << " points and "
              << stats.sounding_labels << " soundings (" << stats.unsupported_points << " unsupported points, "
              << stats.rule_errors << " rule errors, " << stats.missing_symbols << " missing symbols)"
              << " | point triangles " << pointTriangles << ", metadata runs " << pointRuns
              << ", largest batch " << largestBatch << ", peak run storage "
              << largestRuns * sizeof(PointTriangleRun) << " bytes\n";
    return result;
}

} // namespace chart
