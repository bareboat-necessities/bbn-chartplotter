// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "serde/binary.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace chart::packed_geometry {

// OSEA and S-57 source coordinates are signed ten-millionths of a degree. Keep
// the original little-endian 2D WKB structure and delta-code only coordinates
// which reproduce the original binary64 bit pattern. Other WKB stays raw.
inline constexpr std::size_t maxBytes = 2U << 20;

// Schema 11 also packs multipart geometry and 3D soundings. A point or
// multipoint with Z stores one decimal exponent e <= 3 after its type and
// each height as round(z * 10^e), again only when the division restores
// the exact binary64 value. Multipoints omit the implied part headers and
// delta-code across their points.
inline constexpr std::uint32_t multiPoint = 4, pointZ = 1001, multiPointZ = 1004;

namespace detail {

inline constexpr std::int64_t coordinateLimit = 1'800'000'000;
inline constexpr std::int64_t heightLimit = 1'000'000'000'000'000;
inline constexpr std::array<double, 4> heightScale{1, 10, 100, 1000};

inline bool collection(std::uint32_t root) { return root >= 5 && root <= 7; }

// A multipart root fixes its part type. A geometry collection allows any 2D part.
inline bool partAllowed(std::uint32_t root, std::uint32_t type) {
    if (type < 1 || type > 3) return false;
    return root == 7 || type == root - 3;
}

inline bool exactE7(double x, std::int64_t& e7) {
    if (!(x >= -180 && x <= 180) || (x == 0 && std::signbit(x))) return false;
    e7 = std::llround(x * 1e7);
    return static_cast<double>(e7) / 1e7 == x;
}

inline bool exactHeight(double z, unsigned exponent, std::int64_t& scaled) {
    if (!std::isfinite(z) || (z == 0 && std::signbit(z))) return false;
    const auto product = z * heightScale[exponent];
    if (!(std::abs(product) <= static_cast<double>(heightLimit))) return false;
    scaled = std::llround(product);
    return static_cast<double>(scaled) / heightScale[exponent] == z;
}

// Points and multipoints, with or without Z, after the root header.
inline bool packPoints(serde::Reader& reader, serde::Writer& output, std::uint32_t root) {
    const bool z = root > 1000;
    const bool multi = root == multiPoint || root == multiPointZ;
    const auto count = multi ? reader.fixed<std::uint32_t>() : 1U;
    if (count > maxBytes / 21) return false;
    std::vector<std::array<double, 3>> points;
    points.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        if (multi && (reader.byte() != 1 || reader.fixed<std::uint32_t>() != (z ? pointZ : 1U))) return false;
        auto& point = points.emplace_back();
        for (unsigned d = 0; d < (z ? 3U : 2U); ++d) point[d] = reader.fixed<double>();
    }
    reader.finish();
    unsigned exponent = 0;
    std::int64_t scaled{};
    if (z) {
        // The smallest exponent that restores every height.
        for (const auto& point : points) {
            while (!exactHeight(point[2], exponent, scaled)) {
                if (++exponent == heightScale.size()) return false;
            }
        }
        output.byte(static_cast<std::uint8_t>(exponent));
    }
    if (multi) output.fixed(count);
    std::array<std::int64_t, 3> last{};
    for (const auto& point : points) {
        std::array<std::int64_t, 3> value{};
        if (!exactE7(point[0], value[0]) || !exactE7(point[1], value[1]) ||
            (z && !exactHeight(point[2], exponent, value[2]))) return false;
        for (unsigned d = 0; d < (z ? 3U : 2U); ++d) {
            output.integer(value[d] - last[d]);
            last[d] = value[d];
        }
    }
    return true;
}

inline bool unpackPoints(serde::Reader& reader, serde::Writer& output, std::uint32_t root) {
    const bool z = root > 1000;
    const bool multi = root == multiPoint || root == multiPointZ;
    unsigned exponent = 0;
    if (z && (exponent = reader.byte()) >= heightScale.size()) return false;
    const auto count = multi ? reader.fixed<std::uint32_t>() : 1U;
    if (count > maxBytes / 21) return false;
    if (multi) output.fixed(count);
    std::array<std::int64_t, 3> last{};
    for (std::uint32_t i = 0; i < count; ++i) {
        if (multi) {
            output.byte(1);
            output.fixed(z ? pointZ : 1U);
        }
        for (unsigned d = 0; d < (z ? 3U : 2U); ++d) {
            const auto limit = d < 2 ? coordinateLimit : heightLimit;
            const auto delta = reader.integer();
            if (delta < -limit - last[d] || delta > limit - last[d]) return false;
            last[d] += delta;
            output.fixed(d < 2 ? static_cast<double>(last[d]) / 1e7
                               : static_cast<double>(last[d]) / heightScale[exponent]);
        }
    }
    reader.finish();
    return true;
}

} // namespace detail

// `extended` admits the schema 11 shapes when packing. Unpacking reads all.
template<bool packing>
bool transcode(serde::View input, serde::Writer& output, bool extended = true) {
    serde::Reader reader(input);
    const auto word = [&] {
        const auto n = reader.fixed<std::uint32_t>();
        output.fixed(n);
        return n;
    };
    const auto header = [&] {
        if (reader.byte() != 1) serde::invalid();
        output.byte(1);
        return word();
    };
    const auto root = header();
    const bool points = root == multiPoint || root == pointZ || root == multiPointZ;
    if ((points || root == 5 || root == 6) && packing && !extended) return false;
    if (points) {
        return packing ? detail::packPoints(reader, output, root) : detail::unpackPoints(reader, output, root);
    }
    const bool multipart = detail::collection(root);
    const auto parts = multipart ? word() : 1U;
    for (std::uint32_t part = 0; part < parts; ++part) {
        const auto type = multipart ? header() : root;
        if (multipart ? !detail::partAllowed(root, type) : type < 1 || type > 3) return false;
        const auto rings = type == 3 ? word() : 1U;
        for (std::uint32_t ring = 0; ring < rings; ++ring) {
            const auto points = type == 1 ? 1U : word();
            if (points > maxBytes / 16) return false;
            std::int64_t last[2]{};
            for (std::uint32_t i = 0; i < points; ++i) {
                for (auto& previous : last) {
                    constexpr auto limit = detail::coordinateLimit;
                    if constexpr (packing) {
                        std::int64_t e7{};
                        if (!detail::exactE7(reader.fixed<double>(), e7)) return false;
                        output.integer(e7 - previous);
                        previous = e7;
                    } else {
                        const auto delta = reader.integer();
                        if (delta < -limit - previous || delta > limit - previous) return false;
                        previous += delta;
                        output.fixed(static_cast<double>(previous) / 1e7);
                    }
                }
            }
        }
    }
    reader.finish();
    return true;
}

inline bool pack(serde::View wkb, serde::Writer& scratch, bool extended = false) {
    if (wkb.size() < 21 || wkb.size() > maxBytes || wkb.front() != 1) return false;
    scratch.clear();
    try {
        return transcode<true>(wkb, scratch, extended) && scratch.data().size() < wkb.size();
    } catch (const std::runtime_error&) {
        // An unrecognized source format is still a valid opaque record.
        return false;
    }
}

// OSEA stores the outline of a polygon as a separate boundary record that
// immediately follows it. Each line of the outline repeats a run of one of
// the polygon's rings, possibly reversed or across its closing point. Such
// a record stores, for every line, the ring and the first position instead
// of its coordinates. The leading byte order becomes `derivedMarker`.
inline constexpr std::uint8_t derivedMarker = 2;

namespace detail {

using Point = std::array<std::int64_t, 2>;
using Rings = std::vector<std::vector<Point>>;

// Copy the WKB structure of one record and let `line` consume and write the
// points of each line or ring. Returns false for unsupported structure.
template<class Line>
bool walk(serde::Reader& reader, serde::Writer& output, std::uint8_t marker, std::uint8_t written,
          const Line& line) {
    const auto word = [&] {
        const auto n = reader.fixed<std::uint32_t>();
        output.fixed(n);
        return n;
    };
    const auto header = [&](std::uint8_t expected, std::uint8_t replacement) {
        if (reader.byte() != expected) serde::invalid();
        output.byte(replacement);
        return word();
    };
    const auto root = header(marker, written);
    const bool multipart = collection(root);
    const auto parts = multipart ? word() : 1U;
    for (std::uint32_t part = 0; part < parts; ++part) {
        const auto type = multipart ? header(1, 1) : root;
        if (multipart ? !partAllowed(root, type) : type < 1 || type > 3) return false;
        const auto rings = type == 3 ? word() : 1U;
        for (std::uint32_t ring = 0; ring < rings; ++ring) {
            const auto points = type == 1 ? 1U : word();
            if (points > maxBytes / 2 || !line(type, points)) return false;
        }
    }
    reader.finish();
    return true;
}

inline bool rings(serde::View packed, Rings& result) {
    result.clear();
    serde::Reader reader(packed);
    serde::Writer ignored(maxBytes);
    return walk(reader, ignored, 1, 1, [&](std::uint32_t, std::uint32_t points) {
        auto& ring = result.emplace_back();
        ring.reserve(points);
        Point last{};
        for (std::uint32_t i = 0; i < points; ++i) {
            for (auto& value : last) {
                const auto delta = reader.integer();
                if (delta < -coordinateLimit - value || delta > coordinateLimit - value) return false;
                value += delta;
            }
            ring.push_back(last);
        }
        return true;
    });
}

// The position of step `k` along `ring` from `start`. A closed ring wraps
// past its repeated closing point; an open line does not.
inline std::optional<std::size_t> step(const std::vector<Point>& ring, std::size_t start, bool reverse,
                                       std::uint64_t k) {
    const bool closed = ring.size() > 1 && ring.front() == ring.back();
    const auto cycle = closed ? ring.size() - 1 : ring.size();
    if (start >= cycle) return std::nullopt;
    if (closed) {
        const auto offset = k % cycle;
        return reverse ? (start + cycle - offset) % cycle : (start + offset) % cycle;
    }
    if (reverse) return k <= start ? std::optional(start - k) : std::nullopt;
    return k < cycle - start ? std::optional(start + k) : std::nullopt;
}

inline bool restore(serde::View derived, const Rings& rings, serde::Writer& packed) {
    packed.clear();
    serde::Reader reader(derived);
    return walk(reader, packed, derivedMarker, 1, [&](std::uint32_t type, std::uint32_t points) {
        if (type == 1 || points == 0) return false;
        const auto index = reader.count();
        const auto code = reader.count();
        if (index >= rings.size()) return false;
        const auto& ring = rings[static_cast<std::size_t>(index)];
        const auto start = code >> 1U;
        if (start >= ring.size()) return false;
        Point last{};
        for (std::uint32_t k = 0; k < points; ++k) {
            const auto position = step(ring, static_cast<std::size_t>(start), code & 1U, k);
            if (!position) return false;
            const auto& point = ring[*position];
            for (std::size_t d = 0; d < point.size(); ++d) {
                packed.integer(point[d] - last[d]);
                last[d] = point[d];
            }
        }
        return true;
    });
}

} // namespace detail

// Express a packed boundary record by runs of its owner's packed rings.
// Returns false, leaving `output` unspecified, unless every line is one run
// and the result restores the identical packed bytes.
// Owners above `maxOwnerBytes` keep the boundary coordinates. This bounds the
// scratch to about 24 bytes per owner position.
inline constexpr std::size_t maxOwnerBytes = 256U << 10;

inline bool derive(serde::View boundary, serde::View owner, serde::Writer& output) {
    if (boundary.empty() || owner.empty() || owner.size() > maxOwnerBytes || boundary.front() != 1 ||
        owner.front() != 1)
        return false;
    output.clear();
    try {
        detail::Rings rings;
        if (!detail::rings(owner, rings)) return false;
        // Index ring positions by coordinate. Ties keep ring and position
        // order so the encoding is reproducible.
        struct Slot {
            std::uint32_t ring, index;
        };
        const auto at = [&](Slot slot) -> const detail::Point& { return rings[slot.ring][slot.index]; };
        std::vector<Slot> slots;
        for (std::uint32_t r = 0; r < rings.size(); ++r) {
            const auto& ring = rings[r];
            const bool closed = ring.size() > 1 && ring.front() == ring.back();
            for (std::uint32_t i = 0; i + (closed ? 1 : 0) < ring.size(); ++i) slots.push_back({r, i});
        }
        std::ranges::stable_sort(slots, {}, at);
        std::vector<detail::Point> line;
        serde::Reader reader(boundary);
        const bool written = detail::walk(reader, output, 1, derivedMarker, [&](std::uint32_t type, std::uint32_t points) {
            if (type == 1 || points == 0) return false;
            line.clear();
            detail::Point last{};
            for (std::uint32_t i = 0; i < points; ++i) {
                for (auto& value : last) value += reader.integer();
                line.push_back(last);
            }
            const auto first = std::ranges::lower_bound(slots, line.front(), {}, at);
            for (auto slot = first; slot != slots.end() && at(*slot) == line.front(); ++slot) {
                const auto& ring = rings[slot->ring];
                for (const bool reverse : {false, true}) {
                    bool matches = true;
                    for (std::uint32_t k = 1; k < points && matches; ++k) {
                        const auto position = detail::step(ring, slot->index, reverse, k);
                        matches = position && ring[*position] == line[k];
                    }
                    if (!matches) continue;
                    output.count(slot->ring);
                    output.count((std::uint64_t{slot->index} << 1U) | (reverse ? 1U : 0U));
                    return true;
                }
            }
            return false;
        });
        if (!written || output.data().size() >= boundary.size()) return false;
        serde::Writer check(maxBytes);
        return detail::restore(output.data(), rings, check) && std::ranges::equal(check.data(), boundary);
    } catch (const std::runtime_error&) {
        return false;
    }
}

// Restore the packed bytes of a derived record from its owner's packed geometry.
inline serde::Buffer restore(serde::View derived, serde::View owner) {
    if (derived.empty() || derived.front() != derivedMarker || owner.empty() || owner.front() != 1) serde::invalid();
    detail::Rings rings;
    serde::Writer packed(maxBytes);
    if (!detail::rings(owner, rings) || !detail::restore(derived, rings, packed)) serde::invalid();
    return std::move(packed).take();
}

inline serde::Buffer unpack(serde::View stored, std::int64_t bytes) {
    if (bytes < 21 || bytes > static_cast<std::int64_t>(maxBytes) ||
        stored.size() >= static_cast<std::size_t>(bytes)) serde::invalid();
    serde::Writer wkb(static_cast<std::size_t>(bytes));
    if (!transcode<false>(stored, wkb) || wkb.data().size() != static_cast<std::size_t>(bytes)) serde::invalid();
    return std::move(wkb).take();
}

// GDAL assembles S-57 feature lines and areas from the cell's Edge records,
// which the index also stores. In schema 11 a feature may store each of its
// lines and rings as tokens instead of coordinates. An even token 2n starts
// n + 1 literal points, delta-coded as in packed geometry. An odd token adds
// a whole earlier spatial LineString of the same dataset: (token >> 2) is the
// ZigZag difference from the previously referenced ordinal, initially the
// record's own, and bit 1 reverses the line. After the first point of a line
// an edge starts at the line's last point and adds the rest of its points.
// Points stay literal. The leading byte order becomes
// `edgeMarker`. The writer keeps the form only when it is smaller and
// restores the identical packed bytes.
inline constexpr std::uint8_t edgeMarker = 3;

namespace detail {

// The points of one packed LineString with at least two and at most
// `limit` points. Each point takes at least two bytes.
inline bool line(serde::View packed, std::vector<Point>& points, std::size_t limit = maxBytes / 2) {
    points.clear();
    serde::Reader reader(packed);
    if (reader.byte() != 1 || reader.fixed<std::uint32_t>() != 2) return false;
    const auto count = reader.fixed<std::uint32_t>();
    if (count < 2 || count > limit || count > packed.size() / 2) return false;
    points.reserve(count);
    Point last{};
    for (std::uint32_t i = 0; i < count; ++i) {
        for (auto& value : last) {
            const auto delta = reader.integer();
            if (delta < -coordinateLimit - value || delta > coordinateLimit - value) return false;
            value += delta;
        }
        points.push_back(last);
    }
    reader.finish();
    return true;
}

inline std::uint64_t zigzag(std::int64_t value) {
    return (static_cast<std::uint64_t>(value) << 1) ^ (0ULL - (value < 0));
}

inline std::int64_t unzigzag(std::uint64_t value) {
    return static_cast<std::int64_t>((value >> 1) ^ (0ULL - (value & 1)));
}

inline std::uint64_t mix(std::uint64_t value) {
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31);
}

inline std::uint64_t segment(const Point& first, const Point& second) {
    auto key = mix(static_cast<std::uint64_t>(first[0]));
    for (const auto value : {first[1], second[0], second[1]}) key = mix(key ^ static_cast<std::uint64_t>(value));
    return key;
}

} // namespace detail

// Restore the packed bytes of an edge-referenced record at `ordinal`, or
// with `wkb` its original WKB. `edge(o, limit)` returns the points of the
// spatial LineString at an earlier ordinal o of the same dataset, or throws.
// It may return no points for a line of more than `limit` points. The span
// may expire at the next call. Returns false for an inconsistent record.
template<bool wkb = false, class Edge>
bool restoreEdges(serde::View stored, std::int64_t ordinal, const Edge& edge, serde::Writer& output) {
    output.clear();
    if (stored.empty() || stored.front() != edgeMarker || ordinal <= 0) return false;
    serde::Reader reader(stored);
    std::int64_t previous = ordinal;
    return detail::walk(reader, output, edgeMarker, 1, [&](std::uint32_t type, std::uint32_t points) {
        if (type == 1) {
            for (int d = 0; d < 2; ++d) {
                const auto value = reader.integer();
                if (value < -detail::coordinateLimit || value > detail::coordinateLimit) return false;
                if constexpr (wkb) output.fixed(static_cast<double>(value) / 1e7);
                else output.integer(value);
            }
            return true;
        }
        detail::Point last{};
        std::uint32_t emitted = 0;
        const auto put = [&](const detail::Point& point) {
            for (std::size_t d = 0; d < point.size(); ++d) {
                if constexpr (wkb) output.fixed(static_cast<double>(point[d]) / 1e7);
                else output.integer(point[d] - last[d]);
            }
            last = point;
            ++emitted;
        };
        while (emitted < points) {
            const auto token = reader.count();
            if (!(token & 1)) {
                if ((token >> 1) >= points - emitted) return false;
                for (std::uint64_t i = 0; i <= token >> 1; ++i) {
                    auto point = last;
                    for (auto& value : point) {
                        constexpr auto limit = detail::coordinateLimit;
                        const auto delta = reader.integer();
                        if (delta < -limit - value || delta > limit - value) return false;
                        value += delta;
                    }
                    put(point);
                }
                continue;
            }
            const auto code = token >> 1;
            const auto delta = detail::unzigzag(code >> 1);
            if (delta < -previous || delta >= ordinal - previous) return false;
            previous += delta;
            const std::size_t skip = emitted ? 1 : 0;
            const std::span<const detail::Point> line = edge(previous, std::size_t{points - emitted} + skip);
            const bool reverse = code & 1;
            if (line.size() < 2 || line.size() - skip > points - emitted) return false;
            const auto at = [&](std::size_t i) -> const detail::Point& {
                return line[reverse ? line.size() - 1 - i : i];
            };
            if (skip && at(0) != last) return false;
            for (std::size_t i = skip; i < line.size(); ++i) put(at(i));
        }
        return true;
    });
}

// Earlier spatial LineStrings of one dataset, by their first and last segment.
class EdgeIndex {
public:
    // A dataset keeps at most this many packed bytes and lines. A line
    // longer than `maxLineBytes` is not indexed.
    static constexpr std::size_t maxBytes = 512U << 10;
    static constexpr std::size_t maxLineBytes = 64U << 10;
    static constexpr std::size_t maxEdges = 8192;

    // The heap of a full index between records. While referencing a record
    // the index also uses up to twice its WKB size.
    static constexpr std::size_t maxHeapBytes() {
        return maxBytes + maxEdges * sizeof(Edge) + maxSlots * sizeof(Slot) + 2 * scratchPoints * sizeof(detail::Point);
    }

    void clear() { *this = {}; }
    // Heap in use, for the writer's budget.
    std::size_t bytes() const {
        return store_.capacity() + edges_.capacity() * sizeof(Edge) + table_.capacity() * sizeof(Slot) +
               (line_.capacity() + candidate_.capacity()) * sizeof(detail::Point);
    }

    // Index the packed geometry of a spatial record. Other shapes are ignored.
    void add(std::int64_t ordinal, serde::View packed) {
        if (packed.size() > maxLineBytes || store_.size() + packed.size() > maxBytes || edges_.size() == maxEdges)
            return;
        if (!edges_.empty() && ordinal <= edges_.back().ordinal) return;
        const Release release{*this};
        try {
            if (!detail::line(packed, candidate_)) return;
        } catch (const std::runtime_error&) {
            return;
        }
        const auto& points = candidate_;
        const Edge edge{ordinal, static_cast<std::uint32_t>(store_.size()), static_cast<std::uint32_t>(packed.size()),
                        fingerprint(points[0], points[1]), fingerprint(points.back(), points[points.size() - 2])};
        // Grow by doubling up to the limits, never past them.
        const auto grow = [](auto& items, std::size_t needed, std::size_t limit) {
            if (needed > items.capacity()) items.reserve(std::min(limit, std::max(2 * items.capacity(), needed)));
        };
        grow(store_, store_.size() + packed.size(), maxBytes);
        grow(edges_, edges_.size() + 1, maxEdges);
        store_.insert(store_.end(), packed.begin(), packed.end());
        edges_.push_back(edge);
        if (4 * edges_.size() > table_.size()) {
            // Rebuild in insertion order, so lookups keep it.
            table_.assign(std::min(maxSlots, std::max<std::size_t>(64, 2 * table_.size())), Slot{});
            for (std::uint32_t i = 0; i < edges_.size(); ++i) insert(i);
        } else {
            insert(static_cast<std::uint32_t>(edges_.size() - 1));
        }
    }

    // Express packed 2D geometry of the record at `ordinal` by edge runs.
    // Returns false, leaving `output` unspecified, unless the result is
    // smaller and restores the identical packed bytes. `check` is scratch.
    // Each writer holds at most the packed size. The point scratch holds at
    // most the points of one line twice.
    bool reference(serde::View packed, std::int64_t ordinal, serde::Writer& output, serde::Writer& check) const {
        if (edges_.empty() || packed.empty() || packed.front() != 1 || ordinal <= edges_.back().ordinal) return false;
        output.reset(packed.size());
        const Release release{*this};
        // Candidates that share segments with the line but diverge from it
        // are decoded again at each visit. Bound that work per record.
        work_ = 16 * packed.size() + (64U << 10);
        try {
            serde::Reader reader(packed);
            std::int64_t previous = ordinal;
            bool used = false;
            const bool written = detail::walk(reader, output, 1, edgeMarker, [&](std::uint32_t type, std::uint32_t points) {
                if (type == 1) {
                    output.integer(reader.integer());
                    output.integer(reader.integer());
                    return true;
                }
                auto& line = line_;
                line.clear();
                line.reserve(points);
                detail::Point last{};
                for (std::uint32_t i = 0; i < points; ++i) {
                    for (auto& value : last) value += reader.integer();
                    line.push_back(last);
                }
                std::size_t emitted = 0, first = 0;
                const auto flush = [&](std::size_t end) {
                    if (end == first) return;
                    output.count(static_cast<std::uint64_t>(end - first - 1) << 1);
                    for (auto i = first; i < end; ++i) {
                        const detail::Point base = i ? line[i - 1] : detail::Point{};
                        for (std::size_t d = 0; d < base.size(); ++d) output.integer(line[i][d] - base[d]);
                    }
                };
                while (emitted < line.size()) {
                    const auto match = find(line, emitted);
                    if (!match) {
                        // The first two points start the same edges.
                        emitted = emitted ? emitted + 1 : std::min<std::size_t>(2, line.size());
                        continue;
                    }
                    flush(emitted);
                    const auto delta = edges_[match->index].ordinal - previous;
                    previous = edges_[match->index].ordinal;
                    output.count((detail::zigzag(delta) << 2) | (match->reverse ? 2U : 0U) | 1U);
                    emitted += emitted ? match->length - 1 : match->length;
                    first = emitted;
                    used = true;
                }
                flush(line.size());
                return true;
            });
            if (!written || !used || !work_ || output.data().size() >= packed.size()) return false;
            const auto edge = [&](std::int64_t target, std::size_t limit) -> std::span<const detail::Point> {
                const auto at = std::ranges::lower_bound(edges_, target, {}, &Edge::ordinal);
                if (at == edges_.end() || at->ordinal != target) serde::invalid();
                if (!detail::line(stored(*at), candidate_, limit)) candidate_.clear();
                return candidate_;
            };
            check.reset(packed.size());
            return restoreEdges(output.data(), ordinal, edge, check) && std::ranges::equal(check.data(), packed);
        } catch (const std::runtime_error&) {
            return false;
        }
    }

private:
    struct Edge {
        std::int64_t ordinal;
        std::uint32_t offset, size;
        std::uint32_t forward, backward;
    };
    // An open-addressing table of both ends of every edge. `entry` is the
    // edge index times two plus the reverse flag, plus one; zero is empty.
    struct Slot {
        std::uint32_t fingerprint, entry;
    };
    struct Match {
        std::uint32_t index;
        bool reverse;
        std::size_t length;
    };
    static constexpr std::size_t maxSlots = 4 * maxEdges;
    static constexpr std::size_t scratchPoints = 4096;

    // Keep at most 64 KiB of point scratch between records.
    struct Release {
        const EdgeIndex& index;
        ~Release() {
            for (auto* points : {&index.line_, &index.candidate_})
                if (points->capacity() > scratchPoints) std::vector<detail::Point>{}.swap(*points);
        }
    };

    static std::uint32_t fingerprint(const detail::Point& first, const detail::Point& second) {
        return static_cast<std::uint32_t>(detail::segment(first, second) >> 32);
    }

    serde::View stored(const Edge& edge) const { return {store_.data() + edge.offset, edge.size}; }

    void insert(std::uint32_t index) {
        const auto mask = table_.size() - 1;
        const auto& edge = edges_[index];
        for (const bool reverse : {false, true}) {
            const auto key = reverse ? edge.backward : edge.forward;
            auto i = key & mask;
            while (table_[i].entry) i = (i + 1) & mask;
            table_[i] = {key, 2 * index + (reverse ? 1U : 0U) + 1};
        }
    }

    // The longest indexed edge, the oldest of equal ones, that continues
    // `line` at `emitted`.
    std::optional<Match> find(const std::vector<detail::Point>& line, std::size_t emitted) const {
        const auto start = emitted ? emitted - 1 : 0;
        if (start + 1 >= line.size() || table_.empty()) return std::nullopt;
        const auto key = fingerprint(line[start], line[start + 1]);
        const auto mask = table_.size() - 1;
        std::optional<Match> found;
        for (auto i = key & mask; table_[i].entry && work_; i = (i + 1) & mask) {
            if (table_[i].fingerprint != key) continue;
            const auto index = (table_[i].entry - 1) >> 1;
            const bool reverse = (table_[i].entry - 1) & 1;
            // An edge longer than the rest of the line cannot match.
            const bool fits = detail::line(stored(edges_[index]), candidate_, line.size() - start);
            const auto cost = candidate_.size() + 1;
            if (cost >= work_) {
                // Out of budget: the record keeps its packed coordinates.
                work_ = 0;
                return std::nullopt;
            }
            work_ -= cost;
            if (!fits) continue;
            const auto length = candidate_.size();
            if (found && length <= found->length) continue;
            bool same = true;
            for (std::size_t j = 0; j < length && same; ++j)
                same = line[start + j] == candidate_[reverse ? length - 1 - j : j];
            if (same) found = Match{index, reverse, length};
        }
        return found;
    }

    std::vector<std::uint8_t> store_;
    std::vector<Edge> edges_;
    std::vector<Slot> table_;
    mutable std::vector<detail::Point> line_, candidate_;
    // Decoded candidate points left for the current record.
    mutable std::size_t work_{};
};

} // namespace chart::packed_geometry
