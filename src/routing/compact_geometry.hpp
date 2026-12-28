// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once
#include "util/xxhash64.hpp"

#include <bit>
#include <algorithm>
#include <array>
#include <cstring>
#include <span>
#include <cmath>
#include <optional>
#include <utility>
#include <vector>

namespace chart_api::chart::routing::compact {
using Buffer = std::vector<std::uint8_t>;
using View = std::span<const std::uint8_t>;
using Point = std::array<double, 2>;
enum class Codec : std::uint8_t { raw = 0, vertices = 1, triangles = 2 };
enum class Path : std::uint8_t { unchanged = 0, mask = 1, rotated = 2 };
enum class Kind : std::uint32_t { point = 1, line, polygon, multiPoint, multiLine, multiPolygon, collection };
constexpr std::size_t maxShape = 2u << 20, maxMesh = 8u << 20;

inline std::int64_t digest(View data) {
    ::chart::Xxh64 h;
    h.add(data.data(), data.size());
    return std::bit_cast<std::int64_t>(h.value());
}

struct Invalid {};
inline void require(bool ok) {
    if (!ok) throw Invalid{};
}

template<class T> inline T take(View &v) {
    static_assert(std::endian::native == std::endian::little);
    require(v.size() >= sizeof(T));
    T x;
    std::memcpy(&x, v.data(), sizeof(T));
    v = v.subspan(sizeof(T));
    return x;
}
template<class T> inline void put(Buffer &out, T x) {
    auto n = out.size();
    out.resize(n + sizeof(T));
    std::memcpy(out.data() + n, &x, sizeof(T));
}
inline void append(Buffer &out, View bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

// Only 2D little-endian ISO WKB is eligible. Keep all other encodings verbatim.
// Visit fixed header bytes and coordinate runs separately, including holes.
template<class Headers, class Points>
inline void walk(View &src, Headers &header, Points &points, unsigned depth = 0) {
    require(depth < 24);
    auto start = src;
    require(take<std::uint8_t>(src) == 1);
    auto kind = take<Kind>(src);
    require(kind >= Kind::point && kind <= Kind::collection);
    if (kind == Kind::point) {
        (void)take<Point>(src);
        header(start.first(21));
        return;
    }
    auto count = kind == Kind::line ? 1u : take<std::uint32_t>(src);
    header(start.first(start.size() - src.size()));
    require(count <= src.size() / 4);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (kind >= Kind::multiPoint) {
            walk(src, header, points, depth + 1);
            continue;
        }
        const auto n = take<std::uint32_t>(src);
        require(n <= src.size() / sizeof(Point));
        points(src.first(n * sizeof(Point)), n, kind == Kind::polygon);
        src = src.subspan(n * sizeof(Point));
    }
}

inline View vertex(View run, std::size_t i) { return run.subspan(i * sizeof(Point), sizeof(Point)); }
inline bool equal(View a, View b) { return std::ranges::equal(a, b); }
inline Buffer begin(Codec codec, View decoded) {
    Buffer data;
    put(data, codec);
    put(data, digest(decoded));
    return data;
}
inline Buffer raw(View data) {
    auto out = begin(Codec::raw, data);
    append(out, data);
    return out;
}

// A topology-preserving simplification may change the starting point of a
// closed ring. Encode that rotation before indexing the retained vertices.
inline Buffer outline(View src, View simplified) {
    if (src.size() > maxShape) return raw(simplified);
    auto out = begin(Codec::vertices, simplified);
    try {
        auto dst = simplified;
        auto header = [&](View bytes) {
            require(dst.size() >= bytes.size() && equal(dst.first(bytes.size()), bytes));
            dst = dst.subspan(bytes.size());
        };
        auto points = [&](View run, std::uint32_t n, bool ring) {
            const auto m = take<std::uint32_t>(dst);
            require(m <= n && m <= dst.size() / sizeof(Point));
            const auto keep = dst.first(m * sizeof(Point));
            dst = dst.subspan(keep.size());
            if (equal(run, keep)) {
                put(out, Path::unchanged);
                return;
            }
            std::uint32_t start = 0;
            if (ring && m && n > 1 && equal(vertex(run, 0), vertex(run, n-1))) {
                while (start < n-1 && !equal(vertex(run, start), vertex(keep, 0))) ++start;
                require(start < n-1);
            }
            put(out, start ? Path::rotated : Path::mask);
            if (start) put(out, start);
            const auto offset = out.size();
            out.resize(offset + (n+7)/8);
            std::uint32_t j = 0;
            for (std::uint32_t i = 0; i < n && j < m; ++i) {
                if (equal(vertex(run, start ? (start+i) % (n-1) : i), vertex(keep, j))) {
                    out[offset+i/8] |= std::uint8_t(1u << (i%8));
                    ++j;
                }
            }
            require(j == m);
        };
        walk(src, header, points);
        require(src.empty() && dst.empty() && out.size() < simplified.size()+9);
        return out;
    } catch (Invalid &) { return raw(simplified); }
}

inline std::optional<Buffer> restoreOutline(View src, View data) try {
    auto mode = take<Codec>(data);
    auto expected = take<std::int64_t>(data);
    Buffer out;
    if (mode == Codec::raw) {
        require(!data.empty() && data.size() < src.size() && digest(data) == expected);
        return Buffer(data.begin(), data.end());
    }
    require(mode == Codec::vertices && src.size() <= maxShape);
    const auto original = src.size();
    auto header = [&](View bytes) { append(out, bytes); };
    auto points = [&](View run, std::uint32_t n, bool ring) {
        auto code = take<Path>(data);
        if (code == Path::unchanged) {
            put(out, n);
            append(out, run);
            return;
        }
        require(code == Path::mask || code == Path::rotated);
        std::uint32_t start = 0;
        if (code == Path::rotated) {
            start = take<std::uint32_t>(data);
            require(ring && n > 1 && start && start < n-1 && equal(vertex(run, 0), vertex(run, n-1)));
        }
        auto offset = out.size();
        std::uint32_t kept = 0;
        put(out, kept);
        require(data.size() >= (n+7)/8);
        for (std::uint32_t i = 0; i < n; ++i) {
            if (data[i/8] & (1u << (i%8))) {
                append(out, vertex(run, start ? (start+i) % (n-1) : i));
                ++kept;
            }
        }
        data = data.subspan((n+7)/8);
        std::memcpy(out.data()+offset, &kept, sizeof(kept));
    };
    walk(src, header, points);
    require(src.empty() && data.empty() && !out.empty() && out.size() < original && digest(out) == expected);
    return out;
} catch (Invalid &) { return {}; }

inline std::vector<Point> vertices(View src) {
    require(src.size() <= maxShape);
    std::vector<Point> result;
    result.reserve(src.size() / sizeof(Point));
    auto header = [](View) {};
    auto points = [&](View run, std::uint32_t, bool) {
        while (!run.empty()) {
            auto p = take<Point>(run);
            require(std::abs(p[0]) <= 180 && std::abs(p[1]) <= 90);
            result.push_back(p);
        }
    };
    walk(src, header, points);
    require(src.empty());
    return result;
}

inline void portal(Buffer &out, const Point &a, const Point &b) {
    for (unsigned d = 0; d < 2; ++d)
        put(out, static_cast<std::int32_t>(std::llround(((a[d]+b[d])/2) * 1.e7)));
}

inline Buffer triangles(View src, View portals, std::span<const Point> corners) {
    if (corners.size() * 8 != portals.size()) return raw(portals);
    try {
        auto points = vertices(src);
        // The table stores only ordinals. Keep the first occurrence of a
        // shared vertex so a repeated ring closure has a stable index.
        const auto capacity = std::bit_ceil(2 * points.size() + 1);
        constexpr auto empty = UINT32_MAX;
        std::vector<std::uint32_t> table(capacity,empty);
        const auto locate = [&](const Point& point) -> std::uint32_t& {
            const auto bits = [](double d) { return std::bit_cast<std::uint64_t>(d == 0 ? 0.0 : d); };
            auto h = bits(point[0]) ^ std::rotl(bits(point[1]),31);
            h = (h ^ (h >> 30)) * 0xbf58476d1ce4e5b9ULL;
            h = (h ^ (h >> 27)) * 0x94d049bb133111ebULL;
            h ^= h >> 31;
            for (unsigned probe=0; probe<64; ++probe) {
                auto& entry = table[(h+probe) & (capacity-1)];
                if (entry == empty || points[entry] == point) return entry;
            }
            throw Invalid{};
        };
        for (std::uint32_t i=0; i<points.size(); ++i) {
            auto& entry = locate(points[i]);
            if (entry == empty) entry = i;
        }
        auto out = begin(Codec::triangles, portals);
        out.reserve(9+corners.size()*2);
        std::int32_t previous = 0;
        for (auto &point : corners) {
            const auto entry = locate(point);
            require(entry != empty);
            auto index = static_cast<std::int32_t>(entry);
            auto delta = index - previous;
            previous = index;
            auto v = static_cast<std::uint32_t>(delta < 0 ? -2*delta-1 : 2*delta);
            while (v >= 128) {
                out.push_back(static_cast<std::uint8_t>(128 | (v & 127)));
                v >>= 7;
            }
            out.push_back(static_cast<std::uint8_t>(v));
        }
        if (out.size() < portals.size()+9) return out;
    } catch (Invalid &) {}
    return raw(portals);
}

inline std::optional<Buffer> restoreMesh(View src, View data, std::int64_t count) try {
    require(count > 0 && count <= static_cast<std::int64_t>(maxMesh/24));
    auto mode = take<Codec>(data);
    auto expected = take<std::int64_t>(data);
    if (mode == Codec::raw) {
        require(data.size() == std::size_t(count)*24 && digest(data) == expected);
        return Buffer(data.begin(), data.end());
    }
    require(mode == Codec::triangles && data.size() >= std::size_t(count)*3);
    auto points = vertices(src);
    Buffer out;
    out.reserve(std::size_t(count)*24);
    std::int32_t index = 0;
    for (std::int64_t t = 0; t < count; ++t) {
        std::array<Point, 3> tri;
        for (auto &p : tri) {
            std::uint32_t value = 0;
            for (unsigned shift = 0;; shift += 7) {
                require(shift <= 14);
                auto c = take<std::uint8_t>(data);
                value |= std::uint32_t(c & 127) << shift;
                if (!(c & 128)) break;
            }
            index += value & 1 ? -1-static_cast<std::int32_t>(value/2) : static_cast<std::int32_t>(value/2);
            require(index >= 0 && std::size_t(index) < points.size());
            p = points[index];
        }
        for (unsigned i = 0; i < 3; ++i) portal(out, tri[i], tri[(i+1)%3]);
    }
    require(data.empty() && digest(out) == expected);
    return out;
} catch (Invalid &) { return {}; }
} // namespace chart_api::chart::routing::compact
