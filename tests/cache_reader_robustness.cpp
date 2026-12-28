/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/cache.hpp"
#include "scheduler/resource_manager.hpp"
#include "cache/cache_file.hpp"
#include "util/zstd_codec.hpp"

#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string_view>

namespace {

namespace fs = std::filesystem;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t maxFixtureBytes = 8 * 1024;
constexpr unsigned maximumCases = 100'000;
constexpr unsigned defaultSeed = 5'248'590;

unsigned readUnsigned(std::string_view text) {
    unsigned value{};
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
        throw std::invalid_argument("Expected an unsigned decimal number");
    }
    return value;
}

struct FixtureDirectory {
    FixtureDirectory() {
        auto pattern = (fs::temp_directory_path() / "chart_api-cache-robustness-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot create a temporary cache fixture directory");
        path = std::move(pattern);
    }

    ~FixtureDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    fs::path path;
};

chart::Chart fixtureChart() {
    constexpr auto ink = chart::color(42, 80, 99);
    const auto tile = [](double west) {
        return chart::Tile{
            .origin = {west, 20}, .bounds = {west, 20, west + 25, 45},
            .vertices = {{0, 0, 0, 0, ink}, {25, 0, 0, 0, ink}, {0, 25, 0, 0, ink}},
            .reliefRanges = {{chart::ReliefKind::area, 0, 3}}, .layer = chart::ChartLayer::areas};
    };
    auto mark = tile(50);
    mark.layer = chart::ChartLayer::symbols;
    mark.reliefRanges.clear();
    mark.vertices = {{0, 0, 0, 0, ink}, {0, 0, 25, 0, ink}, {0, 0, 0, 25, ink}};
    mark.markLayout({1, 0, 3, 0, chart::LayoutKind::aid, false,
                     {.feature = 42, .fallbackMpp = 20, .category = chart::VisibilityClass::channelAid}});
    return {.name = "CACHE-ROBUSTNESS", .bounds = {0, 20, 75, 45}, .compilationScale = 25'000,
            .usageBand = 5, .tiles = {tile(0), std::move(mark)}};
}

enum class Mutation { truncate, flipBit, append, replace };

Bytes mutate(const Bytes& original, Mutation mutation, std::mt19937& random) {
    auto bytes = original;
    switch (mutation) {
    case Mutation::truncate:
        bytes.resize(random() % bytes.size());
        break;
    case Mutation::flipBit: {
        const auto byte = random() % bytes.size();
        const auto bit = random() % 8;
        bytes[byte] ^= static_cast<std::uint8_t>(1U << bit);
        break;
    }
    case Mutation::append:
        bytes.push_back(static_cast<std::uint8_t>(random()));
        break;
    case Mutation::replace:
        for (auto& byte : bytes) byte = static_cast<std::uint8_t>(random());
        break;
    }
    return bytes;
}

template<class Read>
bool rejected(Read read) {
    try {
        read();
        return false;
    } catch (const std::runtime_error&) {
        return true;
    }
}

void testCaches(unsigned cases, unsigned seed) {
    const FixtureDirectory fixture;
    const auto originalPath = fixture.path / "original.mesh";
    const auto mutatedPath = fixture.path / "mutated.mesh";
    const auto expected = fixtureChart();
    chart::writeCache(originalPath, expected);
    const auto original = chart::readWholeFile(originalPath, maxFixtureBytes);
    std::mt19937 random(seed);
    Bytes payload(256);
    for (auto& byte : payload) byte = static_cast<std::uint8_t>(random());
    const auto compressed = chart::zstdCompress(payload);

    chart::ResourceManager resources({.cpuBytes = 4U << 20, .temporaryBytes = 2U << 20});
    const auto readChart = [&](const fs::path& path, chart::ChartCacheRead options) {
        auto result = chart::readCache(path, &resources, {}, options);
        if (result.name != expected.name || result.bounds != expected.bounds) {
            throw std::logic_error("Decoded chart fixture metadata changed");
        }
        return result;
    };
    const chart::ChartCacheRead viewport{.region = chart::Bounds{10, 25, 15, 30}, .verifyFrames = true};
    const chart::ChartCacheRead metadata{.metadataOnly = true, .verifyFrames = true};
    {
        const auto full = readChart(originalPath, {});
        if (full.tiles.size() != 2 || readChart(originalPath, viewport).tiles.size() != 1 ||
            full.tiles.back().maxStandardMpp < 20 * chart::maximumVisibilityDensity * chart::optionalVisibilityHysteresis ||
            full.tiles.back().layoutRanges.size() != 1 ||
            full.tiles.back().layoutRanges.front().visibility != expected.tiles.back().layoutRanges.front().visibility ||
            !readChart(originalPath, metadata).geometryCounts || chart::zstdDecompress(compressed, payload.size()) != payload) {
            throw std::logic_error("Could not read the unchanged cache fixtures");
        }
    }

    for (unsigned i = 0; i < cases; ++i) {
        const auto mutation = static_cast<Mutation>(i % 4);
        const auto bytes = mutate(original, mutation, random);
        chart::publishFile(mutatedPath, {bytes});
        // Verified metadata and paged reads also check frames outside the viewport.
        const auto options = i % 3 == 0 ? chart::ChartCacheRead{} : i % 3 == 1 ? viewport : metadata;
        if (!rejected([&] { static_cast<void>(chart::readCache(mutatedPath, &resources, {}, options)); })) {
            throw std::logic_error("A modified prepared chart was accepted at case " + std::to_string(i));
        }
        const auto remaining = resources.snapshot();
        if (remaining.cpuBytes != 0 || remaining.temporaryBytes != 0) {
            throw std::logic_error("A failed prepared chart read leaked a managed reservation");
        }

        // An unchecksummed frame may decode after a bit flip. A short or
        // extended frame and a mismatched decoded size must always fail.
        const auto frame = mutate(compressed, mutation, random);
        const bool failed = rejected([&] { static_cast<void>(chart::zstdDecompress(frame, payload.size())); });
        if ((!failed && (mutation == Mutation::truncate || mutation == Mutation::append)) ||
            !rejected([&] { static_cast<void>(chart::zstdDecompress(compressed, payload.size() + 1)); })) {
            throw std::logic_error("An inconsistent compressed frame was accepted at case " + std::to_string(i));
        }
    }
    std::cout << "Prepared ENC and compressed cache checks passed with " << cases << " cases and seed " << seed << '\n';
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc > 3) throw std::invalid_argument("Usage: cache-reader-robustness [cases [seed]]");
        const auto cases = argc > 1 ? readUnsigned(argv[1]) : 1024;
        const auto seed = argc > 2 ? readUnsigned(argv[2]) : defaultSeed;
        if (cases == 0 || cases > maximumCases) throw std::invalid_argument("Case count must be from 1 to 100000");
        testCaches(cases, seed);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
