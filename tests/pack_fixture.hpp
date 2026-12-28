#pragma once
// Copyright (c) 2026 Mikhail Grushinskiy
// Shared multivolume fixture for the CLI and public storage tests.
#include "charts/pack_roots.hpp"
#include "downloader/http_fetch.hpp"
#include "packs/manager.hpp"
#include "packs/noaa_agreement.hpp"
#include "packs/unpack.hpp"
#include "platform/files.hpp"
#include "sqlite/sqlite.hpp"

#include <nlohmann/json.hpp>
#include <zstd.h>

#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using Files = std::map<std::string, std::string>;

namespace {

constexpr std::string_view pack = "tides-currents";
constexpr std::string_view origin = "https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/";

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    expect(bool(input), "Cannot open " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}
void writeFile(const fs::path& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(bool(output), "Cannot write " + path.string());
}
std::string sha256(std::string_view text) {
    chart_api::packs::Hash hash;
    hash.add(text.data(), text.size());
    return hash.finish();
}
// Incompressible, so that the volumes are about as long as the files.
std::string noise(std::size_t size, std::uint64_t state) {
    std::string text(size, '\0');
    for (auto& ch : text) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        ch = static_cast<char>(state >> 56);
    }
    return text;
}
[[maybe_unused]] std::string database(const fs::path& path) {
    fs::remove(path);
    {
        const auto text = path.u8string();
        const auto db = sqlite::open(reinterpret_cast<const char*>(text.c_str()),
                                     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(), R"(
            PRAGMA page_size=4096;
            CREATE TABLE sample(id INTEGER PRIMARY KEY, name TEXT UNIQUE, data BLOB);
            WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<400)
            INSERT INTO sample SELECT i, 'station ' || i, randomblob(i % 7 * 1500) FROM n;
        )");
    }
    return readFile(path);
}
std::string records(const Files& files) {
    std::string text("BBNPAK5\0", 8);
    for (const auto& [name, body] : files) {
        const auto length = static_cast<std::uint32_t>(name.size());
        const std::uint64_t size = body.size();
        text.append(reinterpret_cast<const char*>(&length), sizeof(length));
        text.append(reinterpret_cast<const char*>(&size), sizeof(size));
        text += name;
        text += body;
    }
    return text;
}
std::string compress(std::string_view text) {
    std::string output(ZSTD_compressBound(text.size()), '\0');
    const auto size = ZSTD_compress(output.data(), output.size(), text.data(), text.size(), 3);
    expect(!ZSTD_isError(size), "Compression failed");
    output.resize(size);
    return output;
}

struct Pack {
    json manifest;
    std::vector<std::string> volumes;

    // Volume boundaries cut through headers, names and file contents.
    Pack(std::string_view revision, const Files& files, std::string_view stream, std::string_view frame,
         std::size_t volumeSize) {
        std::uint64_t installed{};
        for (const auto& [name, body] : files) installed += body.size();
        auto parts = json::array();
        for (std::size_t at = 0; at < frame.size(); at += volumeSize) {
            volumes.emplace_back(frame.substr(at, volumeSize));
            std::ostringstream name;
            name << pack << ".bbnpak." << std::setfill('0') << std::setw(3) << volumes.size();
            parts.push_back({{"name", name.str()}, {"size", volumes.back().size()}, {"sha256", sha256(volumes.back())}});
        }
        manifest = {{"id", pack}, {"name", "Fixture"}, {"revision", revision}, {"type", "hydro"},
            {"provider", "hydro"}, {"region", "world"}, {"collection", "world"}, {"format", "bbn-pack"},
            {"version", chart::packVersion}, {"portable", true}, {"byte_order", "little"}, {"feature_shards", 4}, {"depth_shades", 4},
            {"compatibility", "bbn-cache-5"}, {"dependencies", json::array()}, {"generator", std::string(40, 'a')},
            {"sources", {{"fixture", "generated"}}}, {"attribution", "Generated"},
            {"coverage", {{"type", "MultiPolygon"},
                          {"coordinates", json::parse("[[[[0,0],[1,0],[1,1],[0,1],[0,0]]]]")}}},
            {"installed_size", installed}, {"file_count", files.size()}, {"compressed_size", frame.size()},
            {"content_sha256", sha256(stream)}, {"volumes", parts}};
    }
    Pack(std::string_view revision, const Files& files, std::size_t volumeSize = 700'001)
        : Pack(revision, files, records(files), compress(records(files)), volumeSize) {}

    fs::path save(const fs::path& directory) const {
        fs::remove_all(directory);
        fs::create_directories(directory);
        for (std::size_t i = 0; i < volumes.size(); ++i)
            writeFile(directory / manifest.at("volumes")[i].at("name").get<std::string>(), volumes[i]);
        const auto path = directory / (std::string(pack) + ".manifest.json");
        writeFile(path, manifest.dump());
        return path;
    }
};

}
