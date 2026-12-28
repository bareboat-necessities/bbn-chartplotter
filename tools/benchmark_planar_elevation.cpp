// SPDX-License-Identifier: GPL-3.0-or-later
// Measures a local plane encoding while retaining the regular elevation lattice.
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

#ifdef CHART_API_PLANAR_COMPARE_ZSTD
#include <zstd.h>
#endif

namespace {

constexpr int intervals = 256, side = intervals + 1, sampleCount = side * side;
constexpr int minimumBlock = 4, maximumBlock = 64;
constexpr auto noData = std::numeric_limits<std::int16_t>::min();
using Heights = std::vector<std::int16_t>;
using Payload = std::vector<std::uint8_t>;
using Clock = std::chrono::steady_clock;

enum class Mode { horizontal, affine };
enum class Tag : std::uint8_t { exact, split, horizontal, affine };

struct Limits {
    double height, difference;
    bool operator==(const Limits&) const = default;
};

struct Block {
    int x{}, y{}, size{intervals};

    Block child(int quadrant) const {
        const int half = size / 2;
        return {x + (quadrant % 2) * half, y + (quadrant / 2) * half, half};
    }
};

struct Plane {
    float base{}, dx{}, dy{};
    bool operator==(const Plane&) const = default;

    double height(int x, int y) const {
        return static_cast<double>(base) + static_cast<double>(dx) * x + static_cast<double>(dy) * y;
    }

    std::int16_t sample(int x, int y) const {
        return static_cast<std::int16_t>(std::lround(std::clamp(height(x, y), -32767.0, 32767.0)));
    }
};

struct Candidate {
    Block block;
    Plane plane{};
    Limits errors{};
    int firstChild{-1};
    bool valid{};
};

struct Plan {
    int omitted{}, planes{};
    std::size_t bytes{1};
};

struct Moments {
    std::int64_t z{}, xz{}, yz{};
    int land{}, missing{};
};

Moments combine(Moments a, Moments b, int sign = 1) {
    return {a.z + sign * b.z, a.xz + sign * b.xz, a.yz + sign * b.yz,
            a.land + sign * b.land, a.missing + sign * b.missing};
}

class IntegralMoments {
public:
    explicit IntegralMoments(const Heights& heights) : table_((side + 1) * (side + 1)) {
        for (int y = 0; y < side; ++y) {
            Moments row;
            for (int x = 0; x < side; ++x) {
                const int z = heights[y * side + x];
                row = combine(row, {z, x * z, y * z, z > 0, z == noData});
                table_[(y + 1) * (side + 1) + x + 1] = combine(row, at(x + 1, y));
            }
        }
    }

    Moments get(Block block) const {
        const int x1 = block.x + block.size + 1, y1 = block.y + block.size + 1;
        const auto below = combine(at(x1, y1), at(block.x, y1), -1);
        const auto above = combine(at(x1, block.y), at(block.x, block.y), -1);
        return combine(below, above, -1);
    }

private:
    const Moments& at(int x, int y) const { return table_[y * (side + 1) + x]; }

    std::vector<Moments> table_;
};

constexpr int index(int x, int y) { return y * side + x; }

constexpr int surface(std::int16_t z) {
    if (z == noData) return -1;
    return z > 0 ? 1 : 0;
}

bool onPerimeter(int x, int y, int size) {
    return x == 0 || x == size || y == 0 || y == size;
}

void fit(Candidate& candidate, Mode mode, const Heights& heights, const IntegralMoments* integral) {
    const auto [originX, originY, size] = candidate.block;
    const double center = size * 0.5;
    const int material = surface(heights[index(originX, originY)]);
    if (material < 0) return;

    Moments moments;
    const int knots = size + 1;
    if (integral) {
        moments = integral->get(candidate.block);
        if (moments.missing || (moments.land != 0 && moments.land != knots * knots)) return;
    } else {
        for (int y = originY; y <= originY + size; ++y) {
            for (int x = originX; x <= originX + size; ++x) {
                const int sample = heights[index(x, y)];
                if (surface(static_cast<std::int16_t>(sample)) != material) return;
                moments.z += sample;
                moments.xz += x * sample;
                moments.yz += y * sample;
            }
        }
    }
    const double centeredSquares = size * (size + 2.0) * knots * knots / 12.0;
    const double dx = mode == Mode::affine ? (moments.xz - (originX + center) * moments.z) / centeredSquares : 0.0;
    const double dy = mode == Mode::affine ? (moments.yz - (originY + center) * moments.z) / centeredSquares : 0.0;
    const Plane plane{static_cast<float>(moments.z / static_cast<double>(knots * knots) - center * (dx + dy)),
                      static_cast<float>(dx), static_cast<float>(dy)};

    std::array<int, maximumBlock + 1> previousRow{};
    Limits errors{};
    for (int y = 0; y <= size; ++y) {
        int previous{};
        for (int x = 0; x <= size; ++x) {
            const auto source = heights[index(originX + x, originY + y)];
            const auto decoded = onPerimeter(x, y, size) ? source : plane.sample(x, y);
            if (surface(decoded) != material) return;
            const int residual = decoded - source;
            errors.height = std::max({errors.height, std::abs(plane.height(x, y) - source),
                                     static_cast<double>(std::abs(residual))});
            if (x) errors.difference = std::max(errors.difference, static_cast<double>(std::abs(residual - previous)));
            if (y) errors.difference = std::max(errors.difference, static_cast<double>(std::abs(residual - previousRow[x])));
            previous = previousRow[x] = residual;
        }
    }
    candidate.plane = plane;
    candidate.errors = errors;
    candidate.valid = true;
}

std::vector<Candidate> evaluate(Mode mode, const Heights& heights, const IntegralMoments* integral) {
    std::vector<Candidate> nodes(1);
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const auto block = nodes[i].block;
        if (block.size <= maximumBlock) fit(nodes[i], mode, heights, integral);
        if (block.size == minimumBlock) continue;
        nodes[i].firstChild = static_cast<int>(nodes.size());
        for (int quadrant = 0; quadrant < 4; ++quadrant) nodes.push_back({.block = block.child(quadrant)});
    }
    return nodes;
}

Plan choose(std::span<const Candidate> nodes, std::span<Tag> tags, int i, Mode mode, Limits limits) {
    const auto& node = nodes[i];
    if (node.valid && node.errors.height <= limits.height && node.errors.difference <= limits.difference) {
        tags[i] = mode == Mode::horizontal ? Tag::horizontal : Tag::affine;
        const int inner = node.block.size - 1;
        return {inner * inner, 1, 1 + (mode == Mode::horizontal ? sizeof(float) : 3 * sizeof(float))};
    }
    tags[i] = Tag::exact;
    if (node.firstChild < 0) return {};
    Plan split;
    for (int child = node.firstChild; child < node.firstChild + 4; ++child) {
        const auto path = choose(nodes, tags, child, mode, limits);
        split.omitted += path.omitted;
        split.planes += path.planes;
        split.bytes += path.bytes;
    }
    if (split.bytes >= 1 + 2 * static_cast<std::size_t>(split.omitted)) return {};
    tags[i] = Tag::split;
    return split;
}

template<class T>
void append(Payload& payload, T value) {
    for (std::size_t i = 0; i < sizeof(T); ++i) payload.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}

template<class T>
T consume(std::span<const std::uint8_t>& payload) {
    if (payload.size() < sizeof(T)) throw std::runtime_error("Truncated planar payload");
    std::uint32_t result{};
    for (std::size_t i = 0; i < sizeof(T); ++i) result |= static_cast<std::uint32_t>(payload[i]) << (8 * i);
    payload = payload.subspan(sizeof(T));
    return static_cast<T>(result);
}

template<class Operation>
void interior(Block block, Operation operation) {
    for (int y = 1; y < block.size; ++y) {
        for (int x = 1; x < block.size; ++x) operation(index(block.x + x, block.y + y), x, y);
    }
}

void encodeTree(std::span<const Candidate> nodes, std::span<const Tag> tags, int slot,
                Payload& payload, std::vector<bool>& omitted) {
    const auto tag = tags[slot];
    const auto& node = nodes[slot];
    payload.push_back(static_cast<std::uint8_t>(tag));
    if (tag == Tag::split) {
        for (int child = node.firstChild; child < node.firstChild + 4; ++child) {
            encodeTree(nodes, tags, child, payload, omitted);
        }
    } else if (tag == Tag::horizontal || tag == Tag::affine) {
        append(payload, std::bit_cast<std::uint32_t>(node.plane.base));
        if (tag == Tag::affine) {
            append(payload, std::bit_cast<std::uint32_t>(node.plane.dx));
            append(payload, std::bit_cast<std::uint32_t>(node.plane.dy));
        }
        interior(node.block, [&](int i, int, int) { omitted[i] = true; });
    }
}

Payload encode(std::span<const Candidate> nodes, std::span<const Tag> tags, const Heights& source, Plan plan) {
    std::vector<bool> omitted(sampleCount);
    Payload payload;
    const auto expected = plan.bytes + 2 * static_cast<std::size_t>(sampleCount - plan.omitted);
    payload.reserve(expected);
    encodeTree(nodes, tags, 0, payload, omitted);
    for (int i = 0; i < sampleCount; ++i) {
        if (!omitted[i]) append(payload, std::bit_cast<std::uint16_t>(source[i]));
    }
    if (payload.size() != expected) throw std::runtime_error("Invalid planar payload accounting");
    return payload;
}

void decodeTree(Block block, std::span<const std::uint8_t>& payload, Heights& result, std::vector<bool>& reconstructed) {
    const auto tag = static_cast<Tag>(consume<std::uint8_t>(payload));
    switch (tag) {
    case Tag::exact: return;
    case Tag::split:
        if (block.size <= minimumBlock) throw std::runtime_error("Invalid planar block child");
        for (int quadrant = 0; quadrant < 4; ++quadrant) decodeTree(block.child(quadrant), payload, result, reconstructed);
        return;
    case Tag::horizontal:
    case Tag::affine:
        break;
    default:
        throw std::runtime_error("Invalid planar block tag");
    }
    if (block.size > maximumBlock || block.size < minimumBlock) throw std::runtime_error("Invalid planar block size");
    Plane plane{std::bit_cast<float>(consume<std::uint32_t>(payload))};
    if (tag == Tag::affine) {
        plane.dx = std::bit_cast<float>(consume<std::uint32_t>(payload));
        plane.dy = std::bit_cast<float>(consume<std::uint32_t>(payload));
    }
    if (!std::isfinite(plane.base) || !std::isfinite(plane.dx) || !std::isfinite(plane.dy)) {
        throw std::runtime_error("Invalid planar coefficients");
    }
    interior(block, [&](int i, int x, int y) {
        result[i] = plane.sample(x, y);
        reconstructed[i] = true;
    });
}

Heights decode(std::span<const std::uint8_t> payload) {
    Heights result(sampleCount);
    std::vector<bool> reconstructed(sampleCount);
    decodeTree({}, payload, result, reconstructed);
    for (int i = 0; i < sampleCount; ++i) {
        if (!reconstructed[i]) result[i] = std::bit_cast<std::int16_t>(consume<std::uint16_t>(payload));
    }
    if (!payload.empty()) throw std::runtime_error("Unexpected trailing planar payload bytes");
    return result;
}

struct Measurements {
    int height{}, difference{};
    double squaredHeight{};
};

Measurements verify(const Heights& source, const Heights& reconstructed, Limits limits) {
    Measurements measurements;
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) {
            const int i = index(x, y);
            const int residual = reconstructed[i] - source[i];
            if (surface(source[i]) != surface(reconstructed[i])) throw std::runtime_error("Planar bake changed surface class");
            bool protectedSample = onPerimeter(x, y, intervals) || source[i] == noData;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (x + dx < 0 || x + dx >= side || y + dy < 0 || y + dy >= side) continue;
                    protectedSample |= surface(source[i]) != surface(source[index(x + dx, y + dy)]);
                }
            }
            if (protectedSample && residual) throw std::runtime_error("Planar bake changed boundary or coastal sample");
            measurements.height = std::max(measurements.height, std::abs(residual));
            measurements.squaredHeight += residual * residual;
            if (x) {
                const int dx = residual - (reconstructed[i - 1] - source[i - 1]);
                measurements.difference = std::max(measurements.difference, std::abs(dx));
            }
            if (y) {
                const int dy = residual - (reconstructed[i - side] - source[i - side]);
                measurements.difference = std::max(measurements.difference, std::abs(dy));
            }
        }
    }
    if (measurements.height > limits.height || measurements.difference > limits.difference) {
        throw std::runtime_error("Decoded planar block exceeded error bound");
    }
    return measurements;
}

Heights readCrop(const std::filesystem::path& path) {
    std::ifstream stream(path);
    if (!stream) throw std::runtime_error("Cannot open elevation crop " + path.string());
    Heights heights(sampleCount);
    for (auto& height : heights) {
        double x{}, y{}, z{};
        if (!(stream >> x >> y >> z) || !std::isfinite(z) || std::trunc(z) != z || z < noData || z > 32767) {
            throw std::runtime_error("Expected a complete 257 x 257 integer-metre GDAL XYZ crop");
        }
        height = static_cast<std::int16_t>(z);
    }
    if (stream >> std::ws && stream.peek() != std::char_traits<char>::eof()) {
        throw std::runtime_error("Unexpected samples after a 257 x 257 elevation crop");
    }
    return heights;
}

template<class Elevation>
Heights fixture(Elevation elevation) {
    Heights heights(sampleCount);
    for (int y = 0; y < side; ++y) {
        for (int x = 0; x < side; ++x) heights[index(x, y)] = static_cast<std::int16_t>(elevation(x, y));
    }
    return heights;
}

double milliseconds(Clock::time_point since) {
    return std::chrono::duration<double, std::milli>(Clock::now() - since).count();
}

#ifdef CHART_API_PLANAR_COMPARE_ZSTD
std::size_t compressedBytes(std::span<const std::uint8_t> payload) {
    Payload compressed(ZSTD_compressBound(payload.size()));
    const auto bytes = ZSTD_compress(compressed.data(), compressed.size(), payload.data(), payload.size(),
                                     ZSTD_CLEVEL_DEFAULT);
    if (ZSTD_isError(bytes)) throw std::runtime_error(ZSTD_getErrorName(bytes));
    return bytes;
}
#endif

void benchmark(std::string_view name, const Heights& heights) {
#ifdef CHART_API_PLANAR_COMPARE_ZSTD
    const std::array denseNodes{Candidate{}};
    const std::array dense{Tag::exact};
    const auto denseBytes = compressedBytes(encode(denseNodes, dense, heights, {}));
#endif
    auto start = Clock::now();
    const IntegralMoments moments(heights);
    const auto integralMs = milliseconds(start);
    for (const auto mode : {Mode::horizontal, Mode::affine}) {
        start = Clock::now();
        const auto scanned = evaluate(mode, heights, nullptr);
        const auto scanMs = milliseconds(start);
        start = Clock::now();
        const auto candidates = evaluate(mode, heights, &moments);
        const auto fitMs = milliseconds(start);
        for (std::size_t i = 0; i < candidates.size(); ++i) {
            const auto& a = scanned[i];
            const auto& b = candidates[i];
            if (a.valid != b.valid || a.plane != b.plane || a.errors != b.errors) {
                throw std::runtime_error("Integral moments disagreed with direct block fitting");
            }
        }
        std::vector<Tag> tags(candidates.size());
        for (const Limits limits : {Limits{0, 0}, {1, 1}, {2, 1}, {2, 2}, {5, 2}, {5, 5}}) {
            start = Clock::now();
            const auto plan = choose(candidates, tags, 0, mode, limits);
            const auto payload = encode(candidates, tags, heights, plan);
            const auto encodeMs = milliseconds(start);
            start = Clock::now();
            const auto reconstructed = decode(payload);
            const auto decodeMs = milliseconds(start);
            const auto results = verify(heights, reconstructed, limits);
            std::cout << name << ',' << (mode == Mode::affine ? "affine" : "horizontal") << ','
                      << limits.height << ',' << limits.difference << ',' << plan.planes << ','
                      << sampleCount - plan.omitted << ',' << payload.size() << ',' << results.height << ','
                      << std::sqrt(results.squaredHeight / sampleCount) << ',' << results.difference << ','
                      << scanMs << ',' << integralMs << ',' << fitMs << ',' << encodeMs << ',' << decodeMs;
#ifdef CHART_API_PLANAR_COMPARE_ZSTD
            std::cout << ',' << denseBytes << ',' << compressedBytes(payload);
#endif
            std::cout << '\n';
        }
    }
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::cout << "crop,mode,height_limit_m,difference_limit_m_per_sample,plane_blocks,exact_points,payload_bytes,"
                     "max_error_m,rms_error_m,max_difference_error_m_per_sample,scan_ms,integral_setup_ms,"
                     "integral_fit_ms,encode_ms,decode_ms";
#ifdef CHART_API_PLANAR_COMPARE_ZSTD
        std::cout << ",dense_zstd_bytes,payload_zstd_bytes";
#endif
        std::cout << '\n';
        std::cout << std::fixed << std::setprecision(3);
        benchmark("horizontal-plane", fixture([](int, int) { return -3000; }));
        benchmark("tilted-plane", fixture([](int x, int y) { return -3000 + 2 * x - y; }));
        benchmark("curved-ridge", fixture([](int x, int y) {
            const int profile = std::max(0, 24 - std::abs(x - 128 - (y - 128) / 16));
            return -3000 + profile * profile / 2;
        }));
        benchmark("coast-and-hole", fixture([](int x, int y) {
            if (x >= 105 && x < 137 && y >= 115 && y < 142) return static_cast<int>(noData);
            return (x - 129) * 2 + ((y - 128) / 16);
        }));
        for (int i = 1; i < argc; ++i) {
            const std::filesystem::path path(argv[i]);
            benchmark(path.stem().string(), readCrop(path));
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
