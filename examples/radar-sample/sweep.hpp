#pragma once
#include <chart_api/chart/engine.hpp>
#include <cmath>
#include <stdexcept>

namespace sample {
using namespace chart_api::chart;
using namespace std::chrono_literals;
inline RadarSource scanner(std::string id, std::uint64_t generation, bool sparse = false) {
    return {std::move(id),
            generation,
            sparse ? 8192u : 2048u,
            1024,
            sparse,
            true,
            {{}, {EchoKind::intensity, 12, 235, 45, 255}, {EchoKind::approaching, 255, 0, 255, 255}}};
}
inline RadarSpoke spoke(const RadarSource &source, unsigned slot, std::uint64_t sequence, RadarTime now,
                        GeoPosition antenna = {}, double range = 1000) {
    RadarSpoke row;
    row.angle = (slot + source.slots * 3 / 4) % source.slots; // Heading 90 true.
    row.bearing = slot;
    row.rangeMeters = range;
    row.received = now;
    row.deadline = now + 4s;
    row.sequence = sequence;
    row.antenna = antenna;
    row.samples.resize(source.maxSamples);
    row.samples.back() = 2;
    return row;
}
inline void feed(Radar &radar, const RadarSource &source, GeoPosition antenna, std::uint64_t &sequence,
                 unsigned count, RadarTime now, std::chrono::seconds lifetime = 4s) {
    const unsigned step = source.sparse ? 4 : 1;
    RadarBatch batch{source.id, source.generation, {}};
    for (unsigned j = 0; j < count; ++j) {
        unsigned i = (sequence * step) % source.slots;
        ++sequence;
        if (source.sparse && i > 2048 && i < 4096) continue;
        auto row = spoke(source, i, sequence, now, antenna);
        row.deadline = now + lifetime;
        auto peak = unsigned(600 + 80 * std::sin(i * 6.28318530718 / source.slots * 5));
        for (unsigned k = 0; k < 32; ++k) row.samples[peak + k] = 1;
        if (i % (source.slots / 4) < step * 10 || i % (source.slots / 4) > source.slots / 4 - step * 10)
            for (unsigned k = 880; k <= 920; ++k) row.samples[k] = 2;
        batch.spokes.push_back(std::move(row));
        if (batch.spokes.size() == 256) {
            radar.submit(batch).value();
            batch.spokes.clear();
        }
    }
    if (!batch.spokes.empty()) radar.submit(batch).value();
}
} // namespace sample
