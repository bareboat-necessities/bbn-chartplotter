// Copyright (c) 2026 Mikhail Grushinskiy
#pragma once

#include "serde/binary.hpp"

#include <cmath>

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

inline serde::Buffer unpack(serde::View stored, std::int64_t bytes) {
    if (bytes < 21 || bytes > static_cast<std::int64_t>(maxBytes) ||
        stored.size() >= static_cast<std::size_t>(bytes)) serde::invalid();
    serde::Writer wkb(static_cast<std::size_t>(bytes));
    if (!transcode<false>(stored, wkb) || wkb.data().size() != static_cast<std::size_t>(bytes)) serde::invalid();
    return std::move(wkb).take();
}

} // namespace chart::packed_geometry
