/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "downloader/osea_catalog.hpp"
#include "enc/osea.hpp"
#include "noaa/noaa_catalog.hpp"

#include <osea/reader.hpp>
#include <openssl/evp.h>
#include <fstream>

namespace chart {
namespace fs = std::filesystem;
namespace {

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("OpenSeaMap transfer cancelled");
}

Bounds bounds(const osea::Bounds& b) { return {b[0], b[1], b[2], b[3]}; }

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
    constexpr char digits[] = "0123456789abcdef";
    std::string hex;
    for (auto b : digest) {
        hex += digits[b >> 4];
        hex += digits[b & 15];
    }
    if (hex != expected) throw std::runtime_error("OpenSeaMap SHA-256 mismatch");
}

} // namespace

std::vector<ProviderCell> readOseaCatalogue(const fs::path& path, std::stop_token stop) {
    checkStop(stop);
    auto catalogue = osea::Catalog::open(path);
    const auto& assets = catalogue.metadata.at("assets");
    std::vector<ProviderCell> cells;
    cells.reserve(catalogue.tiles.size());
    for (auto& tile : catalogue.tiles) {
        checkStop(stop);
        const auto pack = tile.file.filename().string();
        const auto& asset = assets.at(pack);
        ProviderCell cell;
        cell.provider = ChartProvider::openseamap;
        cell.producer = chartProvider(cell.provider).producer;
        cell.cell = fs::path(tile.id).stem().string();
        cell.packageId = tile.file.stem().string();
        cell.packageBytes = asset.at("bytes").get<std::uint64_t>();
        // Resolve only content-addressed assets on the pinned release. The
        // upstream reader checks the exact name, grid, gaps and all ranges.
        cell.packageUrl = std::string(oseaRelease) + pack;
        if (asset.at("sha256") != cell.packageId || asset.at("url") != cell.packageUrl) {
            throw std::runtime_error("Invalid OpenSeaMap pack identity");
        }
        // The pack is shared by multiple cells and may retain older slices
        // of this same cell. Only the selected bytes identify the revision.
        cell.packageVersion = tile.sha256;
        cell.coverage.push_back(bounds(tile.bounds));
        cell.compilationScale = oseaPortrayalScale;
        cell.osea = std::make_shared<OseaSlice>(tile.offset, tile.length, std::move(tile.sha256), bounds(tile.display));
        cells.push_back(std::move(cell));
    }
    return cells;
}

std::vector<std::string> oseaReadAhead(const ProviderCatalogue& catalogue, const fs::path& cache,
                                      const ChartViewport& viewport, unsigned prefetchNm, std::stop_token stop) {
    if (!prefetchNm || viewport.maxUsageBand < 3) return {};
    const auto& a = viewport.area;
    const Bounds view{a.west, a.south, a.east < a.west ? a.east + 360 : a.east, a.north};
    // One grid cell beyond the chart. A single pack can also contain tiles
    // hundreds of miles away, which are poor predictions for the next pan.
    const Bounds ring{view.west - .25, view.south - .25, view.east + .25, view.north + .25};
    std::vector<ChartInventoryCell> candidates;
    for (const auto& [id, cell] : catalogue) {
        checkStop(stop);
        if (!cell.osea || !providerCoverageIntersects(cell.coverage.front(), ring) ||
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
    if (fs::file_size(path) != cell.packageBytes) throw std::runtime_error("Incorrect OpenSeaMap pack length");
    std::ifstream input(path, std::ios::binary);
    verifyBytes(input, cell.packageBytes, cell.packageId, stop);
}

void validateOseaTile(const fs::path& path, std::string_view sha256, std::stop_token stop) {
    std::ifstream input(path, std::ios::binary);
    verifyBytes(input, fs::file_size(path), sha256, stop);
}

void recoverOseaTile(const fs::path& cache, std::string_view cell, std::string_view sha256,
                     const fs::path& target, std::stop_token stop) {
    // An installed generation can outlive both its original pack and its
    // catalogue entry. Only trust a replacement slice with the exact digest.
    const auto catalog = providerCataloguePath(cache, ChartProvider::openseamap);
    for (const auto& entry : readOseaCatalogue(catalog, stop)) {
        if (entry.cell != cell || entry.packageVersion != sha256) continue;
        extractOseaTile(providerPackagePath(cache, entry), entry, target, stop);
        return;
    }
    throw std::runtime_error("No matching cached OpenSeaMap tile for " + std::string(cell));
}

void extractOseaTile(const fs::path& pack, const ProviderCell& cell, const fs::path& target, std::stop_token stop) {
    if (!cell.osea) throw std::runtime_error("Missing OpenSeaMap tile descriptor");
    const auto& slice = *cell.osea;
    std::ifstream in(pack, std::ios::binary);
    in.seekg(slice.offset);
    std::ofstream out(target, std::ios::binary);
    verifyBytes(in, slice.length, slice.sha256, stop, &out);
    out.close();
    if (!out || fs::file_size(target) != slice.length) throw std::runtime_error("Incomplete OpenSeaMap tile");
}

} // namespace chart
