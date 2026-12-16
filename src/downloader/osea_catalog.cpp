/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "downloader/osea_catalog.hpp"
#include "noaa/noaa_catalog.hpp"

#include <osea/reader.hpp>
#include <openssl/evp.h>
#include <cmath>
#include <fstream>
#include <utility>

namespace chart {
namespace fs = std::filesystem;
namespace {

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("OpenSeaMap transfer cancelled");
}

Bounds bounds(const osea::Bounds& b) { return {b[0], b[1], b[2], b[3]}; }

// Catalog::open has already validated lowercase SHA-256 strings.
std::array<std::uint8_t, 32> binaryDigest(std::string_view value) {
    std::array<std::uint8_t, 32> digest;
    const auto digit = [](char c) { return c <= '9' ? c - '0' : 10 + c - 'a'; };
    for (std::size_t i = 0; i < digest.size(); ++i)
        digest[i] = static_cast<std::uint8_t>((digit(value[2*i]) << 4) | digit(value[2*i+1]));
    return digest;
}

std::string hexDigest(std::span<const std::uint8_t> digest) {
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    hex.reserve(digest.size() * 2);
    for (auto b : digest) {
        hex += digits[b >> 4];
        hex += digits[b & 15];
    }
    return hex;
}

// Verify the pack on transfer and hash just the chosen slice while copying
// it. CBOR decoding happens once, under the preparation memory reservation.
void verifyBytes(std::istream& input, std::uint64_t length, std::string_view expected,
                 std::stop_token stop, std::ostream* output = nullptr) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || !EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr)) throw std::runtime_error("SHA-256 unavailable");
    std::array<char, 65536> buffer;
    while (length) {
        checkStop(stop);
        const auto size = std::min<std::uint64_t>(length, buffer.size());
        if (!input.read(buffer.data(), size) || (output && !output->write(buffer.data(), size))) {
            throw std::runtime_error("Incomplete OpenSeaMap transfer");
        }
        if (!EVP_DigestUpdate(hash.get(), buffer.data(), size)) throw std::runtime_error("SHA-256 failed");
        length -= size;
    }
    std::array<unsigned char, 32> digest;
    if (!EVP_DigestFinal_ex(hash.get(), digest.data(), nullptr)) {
        throw std::runtime_error("Cannot verify OpenSeaMap data");
    }
    if (hexDigest(digest) != expected) throw std::runtime_error("OpenSeaMap SHA-256 mismatch");
}

} // namespace

const std::string& ProviderCell::archiveId() const { return osea ? osea->pack->id : packageId; }
const std::string& ProviderCell::downloadUrl() const { return osea ? osea->pack->url : packageUrl; }
std::uint64_t ProviderCell::downloadBytes() const { return osea ? osea->pack->bytes : packageBytes; }
std::string ProviderCell::version() const { return osea ? hexDigest(osea->digest) : packageVersion; }

std::vector<ProviderCell> readOseaCatalogue(const fs::path& path, std::stop_token stop) {
    checkStop(stop);
    auto catalogue = osea::Catalog::open(path);
    const auto& assets = catalogue.metadata.at("assets");
    std::vector<ProviderCell> cells;
    cells.reserve(catalogue.tiles.size());
    std::unordered_map<std::string, std::shared_ptr<const OseaPack>> packs;
    packs.reserve(assets.size());
    for (auto& tile : catalogue.tiles) {
        checkStop(stop);
        const auto pack = tile.file.filename().string();
        auto& descriptor = packs[pack];
        if (!descriptor) {
            const auto& asset = assets.at(pack);
            descriptor = std::make_shared<const OseaPack>(tile.file.stem().string(),
                asset.at("url").get<std::string>(), asset.at("bytes").get<std::uint64_t>());
        }
        ProviderCell cell;
        cell.provider = ChartProvider::openseamap;
        cell.producer = osea::Producer::OpenStreetMap;
        cell.cell = fs::path(tile.id).stem().string();
        cell.coverage.push_back(bounds(tile.bounds));
        cell.usage = tile.band;
        cell.compilationScale = osea::bands.at(tile.band - 1).scale;
        // The public reader bounds both fields within a 128 MiB pack.
        if (!std::in_range<std::uint32_t>(tile.offset) || !std::in_range<std::uint32_t>(tile.length))
            throw std::runtime_error("OpenSeaMap slice exceeds pack limits");
        cell.osea = std::make_shared<OseaSlice>(static_cast<std::uint32_t>(tile.offset),
            static_cast<std::uint32_t>(tile.length), tile.featureCount.value(), binaryDigest(tile.sha256),
            descriptor, bounds(tile.display));
        cells.push_back(std::move(cell));
    }
    return cells;
}

std::vector<std::string> oseaReadAhead(const ProviderCatalogue& catalogue, const fs::path& cache,
                                      const ChartViewport& viewport, unsigned prefetchNm, std::stop_token stop) {
    if (!prefetchNm || viewport.maxUsageBand < 3 || viewport.maxUsageBand > 6) return {};
    const auto& a = viewport.area;
    const Bounds view{a.west, a.south, a.east < a.west ? a.east + 360 : a.east, a.north};
    // One grid cell beyond the chart. A single pack can also contain tiles
    // hundreds of miles away, which are poor predictions for the next pan.
    const auto step = osea::bands[viewport.maxUsageBand - 1].step;
    const Bounds ring{view.west - step, view.south - step, view.east + step, view.north + step};
    std::vector<ChartInventoryCell> candidates;
    for (const auto& [id, cell] : catalogue) {
        checkStop(stop);
        if (!cell.osea || cell.usage != viewport.maxUsageBand || !providerCoverageIntersects(cell.coverage.front(), ring) ||
            providerCoverageIntersects(cell.coverage.front(), view) ||
            providerCoverageIntersects(cell.osea->display, view)) continue;
        std::error_code error;
        if (fs::is_regular_file(providerPackagePath(cache, cell), error)) candidates.push_back(cell.inventoryCell(cache));
    }
    if (candidates.empty()) return {};
    const auto centre = viewport.center ? Point{viewport.center->first, viewport.center->second} : view.center();
    auto ids = chartCellsWithinRadius(centre, prefetchNm, candidates, cache, false, false, true, stop);
    if (ids.size() > 4) ids.resize(4);
    return ids;
}

void validateOseaPack(const fs::path& path, const ProviderCell& cell, std::stop_token stop) {
    if (fs::file_size(path) != cell.downloadBytes()) throw std::runtime_error("Incorrect OpenSeaMap pack length");
    std::ifstream input(path, std::ios::binary);
    verifyBytes(input, cell.downloadBytes(), cell.archiveId(), stop);
}

void extractOseaTile(const fs::path& pack, const ProviderCell& cell, const fs::path& target, std::stop_token stop) {
    if (!cell.osea) throw std::runtime_error("Missing OpenSeaMap tile descriptor");
    const auto& slice = *cell.osea;
    std::ifstream in(pack, std::ios::binary);
    in.seekg(slice.offset);
    std::ofstream out(target, std::ios::binary);
    verifyBytes(in, slice.length, cell.version(), stop, &out);
    out.close();
    if (!out || fs::file_size(target) != slice.length) throw std::runtime_error("Incomplete OpenSeaMap tile");

    // Check the catalog count at the common extraction boundary for chart
    // preparation and the offline verifier. Only read the frame directory.
    auto tile = osea::tileIdentity(cell.cell + ".osea");
    tile.file = target;
    tile.featureCount = slice.featureCount;
    osea::Query directory;
    directory.features = directory.surfaces = false;
    osea::read(tile, directory, {}, {}, stop);
}

} // namespace chart
