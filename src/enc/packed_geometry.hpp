// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "serde/binary.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

namespace chart::packed_geometry {

// OSEA source coordinates are signed ten-millionths of a degree. Keep the
// original little-endian 2D WKB structure and delta-code only coordinates
// which reproduce the original binary64 bit pattern. Other WKB stays raw.
inline constexpr std::size_t maxBytes = 2U << 20;

template<bool packing>
bool transcode(serde::View input, serde::Writer& output) {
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
    const auto parts = root == 7 ? word() : 1U;
    for (std::uint32_t part = 0; part < parts; ++part) {
        const auto type = root == 7 ? header() : root;
        if (type < 1 || type > 3) return false;
        const auto rings = type == 3 ? word() : 1U;
        for (std::uint32_t ring = 0; ring < rings; ++ring) {
            const auto points = type == 1 ? 1U : word();
            if (points > maxBytes / 16) return false;
            std::int64_t last[2]{};
            for (std::uint32_t i = 0; i < points; ++i) {
                for (auto& previous : last) {
                    constexpr std::int64_t limit = 1'800'000'000;
                    if constexpr (packing) {
                        const auto x = reader.fixed<double>();
                        if (!(x >= -180 && x <= 180) || (x == 0 && std::signbit(x))) return false;
                        const auto e7 = std::llround(x * 1e7);
                        if (static_cast<double>(e7) / 1e7 != x) return false;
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

inline bool pack(serde::View wkb, serde::Writer& scratch) {
    if (wkb.size() < 21 || wkb.size() > maxBytes || wkb.front() != 1) return false;
    scratch.clear();
    try {
        return transcode<true>(wkb, scratch) && scratch.data().size() < wkb.size();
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
    const auto parts = root == 7 ? word() : 1U;
    for (std::uint32_t part = 0; part < parts; ++part) {
        const auto type = root == 7 ? header(1, 1) : root;
        if (type < 1 || type > 3) return false;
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
            for (auto& value : last) value += reader.integer();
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

} // namespace chart::packed_geometry
