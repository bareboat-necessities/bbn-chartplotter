#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <ranges>
#include <span>
#include <variant>
#include <vector>

namespace chart {

// World coordinates are local to the tile in projected metres. The offsets
// point up along Y and use logical pixels at the symbol's reference size.
struct Vertex {
    float x{};
    float y{};
    float offsetX{};
    float offsetY{};
    std::uint32_t rgba{};
    float u{-1}; // -1 for a solid vertex, otherwise normalized atlas coordinates.
    // On a solid vertex, the minimum scale of a display figure or zero. On an
    // overlay stroke, one: the offsets hold the pen edge that chart.vert reads.
    float v{};
    // Projected metres per reference pixel. Zero fixes the size in pixels;
    // a negative value limits the size to reference pixels when zooming in.
    float offsetScale{};
};
static_assert(sizeof(Vertex) == 32);

// Solid linework around one map position, such as a light ring. Its offsets
// lie in the chart plane and have a bounded size on screen: the full size up
// to its offset scale, then shrinking to the minimum scale on wider views.
constexpr bool isDisplayFigure(const Vertex& vertex) {
    return vertex.u < 0 && vertex.v > 0 && vertex.offsetScale < 0;
}

// The pen of a figure's stroke, for the GPU copy of its corners. The shader
// keeps a legible width when a figure shrinks and smooths both edges, which a
// plain triangle corner cannot describe. The offsets then follow the middle of
// the pen, v is the direction across it in radians, and u packs three integers:
// the half width in 1/64 pixel, the side of the corner and the minimum scale.
// Every value stays below 2^23, so u is exact. Match chart.vert.
constexpr float figurePenOffset = 2;
constexpr float figurePenUnitsPerPixel = 64;
constexpr std::uint32_t figurePenWidthMask = 2047;
constexpr std::uint32_t figurePenOuterSide = 2048;
constexpr float figurePenScaleUnits = 1023;

// Corners of one stroke segment: inner, outer, next inner, outer, next outer, next inner.
inline std::optional<std::array<Vertex, 6>> figurePen(const std::array<Vertex, 6>& quad) {
    const auto same = [&](std::size_t i, std::size_t j) { return !std::memcmp(&quad[i], &quad[j], sizeof(Vertex)); };
    if (!std::ranges::all_of(quad, isDisplayFigure) || !same(1, 3) || !same(2, 5)) return {};
    auto result = quad;
    const auto edge = [&](std::size_t inner, std::size_t outer) {
        const auto &a = quad[inner], &b = quad[outer];
        const auto x = b.offsetX - a.offsetX, y = b.offsetY - a.offsetY;
        const auto width = std::round(std::hypot(x, y) / 2 * figurePenUnitsPerPixel);
        if (!(width >= 1 && width <= figurePenWidthMask) || a.v > 1) return false;
        const auto packed = static_cast<std::uint32_t>(width) |
            static_cast<std::uint32_t>(std::round(a.v * figurePenScaleUnits)) << 12U;
        for (const auto corner : {inner, outer}) {
            auto& vertex = result[corner];
            vertex.offsetX = a.offsetX + x / 2;
            vertex.offsetY = a.offsetY + y / 2;
            vertex.u = -figurePenOffset - static_cast<float>(packed | (corner == outer ? figurePenOuterSide : 0U));
            vertex.v = std::atan2(y, x);
        }
        return true;
    };
    if (!edge(0, 1) || !edge(2, 4)) return {};
    result[3] = result[1];
    result[5] = result[2];
    return result;
}

struct LocalPosition { float x, y; };
struct SolidVertex { float x, y; std::uint32_t rgba; };

// Store all four rotated offsets verbatim. Reconstructing a fourth corner
// from edge vectors would introduce a second rounding of the anchor.
struct GlyphInstance {
    LocalPosition anchor;
    std::uint32_t rgba;
    float scale;
    float u0, v0, u1, v1;
    std::array<LocalPosition, 4> offsets;

    Vertex corner(std::size_t i) const {
        constexpr unsigned corners[]{0, 1, 2, 2, 1, 3};
        const auto c = corners[i];
        return {anchor.x, anchor.y, offsets[c].x, offsets[c].y, rgba,
                c & 1 ? u1 : u0, c & 2 ? v1 : v0, scale};
    }
};
static_assert(sizeof(LocalPosition) == 8 && sizeof(SolidVertex) == 12 && sizeof(GlyphInstance) == 64);

enum class VertexFormat { general, solid, uniform, glyph };

// Offsets in feature, layout and relief ranges always count triangle
// corners. On indexed pages these are index offsets, never vertex IDs.
class TileVertices {
    using Storage = std::variant<std::vector<Vertex>, std::vector<SolidVertex>,
                                 std::vector<LocalPosition>, std::vector<GlyphInstance>>;
    Storage storage_;
    std::variant<std::vector<std::uint16_t>, std::vector<std::uint32_t>> indices_;
    std::uint32_t uniformColor_{};

public:
    TileVertices() = default;
    TileVertices(std::vector<Vertex> vertices) : storage_(std::move(vertices)) {}
    TileVertices(std::initializer_list<Vertex> vertices) : storage_(std::vector<Vertex>(vertices)) {}
    template<std::input_iterator I>
    TileVertices(I first, I last) : storage_(std::vector<Vertex>(first, last)) {}

    // Only the preparation spool constructs mutable, unindexed streams.
    auto& expanded() { return std::get<std::vector<Vertex>>(storage_); }
    const auto& expanded() const { return std::get<std::vector<Vertex>>(storage_); }
    void reserve(std::size_t n) { expanded().reserve(n); }
    void resize(std::size_t n, Vertex v = {}) { expanded().resize(n, v); }
    void clear() { expanded().clear(); }
    void push_back(Vertex v) { expanded().push_back(v); }
    auto& uniform(std::uint32_t color) {
        uniformColor_ = color;
        return storage_.emplace<std::vector<LocalPosition>>();
    }

    template<class V, class I>
    void indexed(std::vector<V> vertices, std::vector<I> indices) {
        storage_ = std::move(vertices);
        indices_ = std::move(indices);
    }

    VertexFormat format() const { return static_cast<VertexFormat>(storage_.index()); }
    auto uniformColor() const { return uniformColor_; }
    bool wide() const { return indices_.index() == 1; }
    std::size_t indexCount() const {
        return std::visit([](const auto& v) { return v.size(); }, indices_);
    }
    std::size_t records() const {
        return std::visit([](const auto& v) { return v.size(); }, storage_);
    }
    std::size_t size() const {
        if (const auto count = indexCount()) return count;
        return records() * (format() == VertexFormat::glyph ? 6 : 1);
    }
    bool empty() const { return !size(); }

    std::size_t record(std::size_t i) const {
        if (!indexCount()) return i;
        return wide() ? std::get<1>(indices_)[i] : std::get<0>(indices_)[i];
    }

    Vertex operator[](std::size_t i) const {
        i = record(i);
        switch (format()) {
        case VertexFormat::solid: {
            const auto& v = std::get<1>(storage_)[i];
            return {v.x, v.y, 0, 0, v.rgba};
        }
        case VertexFormat::uniform: {
            const auto& v = std::get<2>(storage_)[i];
            return {v.x, v.y, 0, 0, uniformColor_};
        }
        case VertexFormat::glyph: return std::get<3>(storage_)[i / 6].corner(i % 6);
        default: return expanded()[i];
        }
    }
    Vertex front() const { return (*this)[0]; }
    Vertex back() const { return (*this)[size() - 1]; }
    auto range(std::size_t first, std::size_t count) const {
        return std::views::iota(first, first + count) |
            std::views::transform([this](std::size_t i) { return (*this)[i]; });
    }
    auto triangle(std::size_t i) const {
        return std::array{(*this)[i], (*this)[i + 1], (*this)[i + 2]};
    }

    std::size_t capacityBytes() const {
        const auto bytes = [](const auto& v) { return v.capacity() * sizeof(v[0]); };
        return std::visit(bytes, storage_) + std::visit(bytes, indices_);
    }
    auto vertexBytes() const {
        return std::visit([](const auto& v) { return std::as_bytes(std::span(v)); }, storage_);
    }
    auto indexBytes() const {
        return std::visit([](const auto& v) { return std::as_bytes(std::span(v)); }, indices_);
    }
    std::size_t uploadBytes() const {
        return (vertexBytes().size() + indexBytes().size() + 3) & ~std::size_t{3};
    }
    void upload(void* destination) const {
        auto* out = static_cast<std::byte*>(destination);
        const auto v = vertexBytes(), i = indexBytes();
        std::memcpy(out, v.data(), v.size());
        uploadFigurePens(out);
        if (!i.empty()) std::memcpy(out + v.size(), i.data(), i.size());
        std::memset(out + v.size() + i.size(), 0, uploadBytes() - v.size() - i.size());
    }

    // Only the GPU copy describes pens, so prepared pages keep their format.
    void uploadFigurePens(std::byte* out) const {
        if (format() != VertexFormat::general || std::ranges::none_of(expanded(), isDisplayFigure)) return;
        for (std::size_t first = 0; first + 6 <= size();) {
            std::array<Vertex, 6> quad;
            for (std::size_t i = 0; i < quad.size(); ++i) quad[i] = (*this)[first + i];
            const auto pen = figurePen(quad);
            if (!pen) {
                first += 3;
                continue;
            }
            // Neighbouring segments share indexed corners and agree on their pen.
            for (std::size_t i = 0; i < pen->size(); ++i) {
                std::memcpy(out + record(first + i) * sizeof(Vertex), &(*pen)[i], sizeof(Vertex));
            }
            first += 6;
        }
    }

    // Accept only exact, complete sprite pairs. A clipped or otherwise
    // irregular tile keeps its original indexed triangles.
    void tryGlyphs() {
        const auto count = size();
        if (format() != VertexFormat::general || count % 6 ||
            count / 6 * sizeof(GlyphInstance) >= capacityBytes()) return;
        std::vector<GlyphInstance> glyphs;
        glyphs.reserve(count / 6);
        for (std::size_t i = 0; i < count; i += 6) {
            const auto a = (*this)[i], b = (*this)[i + 1], c = (*this)[i + 2], d = (*this)[i + 5];
            if (a.u < 0) return;
            GlyphInstance g{{a.x, a.y}, a.rgba, a.offsetScale, a.u, a.v, d.u, d.v,
                            {{{a.offsetX, a.offsetY}, {b.offsetX, b.offsetY},
                              {c.offsetX, c.offsetY}, {d.offsetX, d.offsetY}}}};
            for (unsigned j = 0; j < 6; ++j) {
                const auto original = (*this)[i + j], restored = g.corner(j);
                if (std::memcmp(&original, &restored, sizeof(Vertex))) return;
            }
            glyphs.push_back(g);
        }
        storage_ = std::move(glyphs);
        indices_.emplace<0>();
    }
};

} // namespace chart
