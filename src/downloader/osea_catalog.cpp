/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/
#include "platform/files.hpp"
#include "cache/cache_lock.hpp"
#include "charts/pack_inventory.hpp"
#include "downloader/osea_catalog.hpp"
#include "enc/osea.hpp"
#include "scheduler/resource_manager.hpp"
#include "noaa/noaa_catalog.hpp"

#include <osea/reader.hpp>
#include <openssl/evp.h>
#include <algorithm>
#include <thread>
#include "downloader/downloads.hpp"
#include <cmath>
#include <numbers>
#include <map>
#include <tuple>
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
// it. Decoding happens once, under the preparation memory reservation.
void verifyBytes(std::istream& input, std::uint64_t length, std::string_view expected,
                 std::stop_token stop, std::ostream* output = nullptr) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || !EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr)) throw std::runtime_error("SHA-256 unavailable");
    std::array<char, 65536> buffer;
    while (length) {
        checkStop(stop);
        const auto size = std::min<std::uint64_t>(length, buffer.size());
        if (!input.read(buffer.data(), size)) throw std::runtime_error("Incomplete OpenSeaMap transfer");
        if (output && !output->write(buffer.data(), size))
            throw std::runtime_error("Cannot write OpenSeaMap data");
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
std::string oseaContextFromVersion(std::string_view version) {
    constexpr std::string_view prefix = "hydro-";
    constexpr auto end = prefix.size() + 64;
    if (!version.starts_with(prefix) || version.size() <= end) return {};
    if (version[end] != '@') throw std::runtime_error("Invalid OSEA depth context");
    return osea::tileIdentity(std::string(version.substr(end + 1))).id;
}

std::string ProviderCell::version() const {
    if (!osea) return packageVersion;
    if (osea->depthPath.empty() || !fs::is_regular_file(osea->depthPath)) return hexDigest(osea->digest);
    return completeVersion();
}

std::string ProviderCell::completeVersion() const {
    if (!osea) return packageVersion;
    if (osea->depthPath.empty()) return hexDigest(osea->digest);
    const auto key = hexDigest(osea->digest) + osea->depthSha256;
    std::array<unsigned char, 32> result;
    if (!EVP_Digest(key.data(), key.size(), result.data(), nullptr, EVP_sha256(), nullptr))
        throw std::runtime_error("Cannot fingerprint OSEA layers");
    // The immutable frame uses the enclosing tile's coordinates. Preserve
    // this identity with the staged revision even after catalog eviction.
    if (!osea->depthTile.empty()) return "hydro-" + hexDigest(result) + "@" + osea->depthTile;
    // Persist the same identities used by the cache and the historical soundings opt-out.
    if (osea->depthSource == "PANGAEA.898407") return "points-" + hexDigest(result);
    if (osea->depthSource == "PANGAEA.972153") return "syltgrid-" + hexDigest(result);
    return (osea->depthSource == "PANGAEA.972152" ? "grid-" : "hydro-") + hexDigest(result);
}

static void checkDepthAttribution(const ProviderCell& cell, const fs::path& path, std::stop_token stop,
                                  const ResourceManager* resources, Priority priority) {
    const auto& slice = *cell.osea;
    if (!slice.pack->hydrography) throw std::runtime_error("Missing OSEA depth registry");
    auto tile = osea::tileIdentity(slice.depthTile.empty() ? cell.cell + ".osea" : slice.depthTile);
    tile.depthFile = path;
    tile.depthSource = slice.depthSource;
    tile.depthBytes = slice.depthBytes;
    tile.depthSha256 = slice.depthSha256;
    ResourceReservation workspace;
    if (resources) {
        // The shared verifier holds the complete compressed companion as well
        // as one decoded frame. Account for both before decoding any geometry.
        const auto bytes = fs::file_size(path) + oseaDepthReservation(path, stop);
        auto charge = resources->reserve(ResourceKind::decompression, bytes, stop, priority,
                                         std::chrono::milliseconds(350));
        checkStop(stop);
        if (!charge) throw ResourcePressure("OSEA depth validation exceeds the memory budget");
        workspace = std::move(*charge);
    }
    osea::verifyDepth(tile, *slice.pack->hydrography, stop);
}

// Request bytes [first, end) of a published file, retrying as the content
// network recommends. False means that the server refused the range.
static bool requestRange(const OseaPack& file, const fs::path& incoming, std::uint64_t first, std::uint64_t end,
                         std::stop_token stop, const OseaTransfer& transfer, HttpFetchResult& response) {
    HttpFetchOptions options;
    options.range = std::to_string(first) + "-" + std::to_string(end-1);
    options.identityEncoding = options.checkPayloadSpace = true;
    for (int attempt = 0;; ++attempt) {
        checkStop(stop);
        try {
            if (transfer) transfer(file.url, incoming, file.bytes, stop, options, response);
            else fetchHttps(file.url, incoming, file.bytes, stop, options, response);
            return true;
        } catch (const std::runtime_error& e) {
            checkStop(stop);
            if (response.status == 416) return false;
            if (attempt >= 2 || (response.status != 403 && !dynamic_cast<const RetryableDownloadError*>(&e))) throw;
            for (int i=0; i < (5 << attempt); ++i) {
                checkStop(stop);
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            response = {};
        }
    }
}

// Store one companion under its own digest. Its neighbours in the regional
// file belong to other charts and are not needed here.
static void fetchDepth(const OseaSlice& slice, const fs::path& target, std::stop_token stop,
                       const OseaTransfer& transfer) {
    if (!slice.depthPack) throw std::runtime_error("The OSEA catalog does not publish this depth companion");
    const auto first = slice.depthOffset, end = first + slice.depthBytes, size = slice.depthPack->bytes;
    auto body = target;
    body += ".body";
    try {
        HttpFetchResult response;
        const bool accepted = requestRange(*slice.depthPack, body, first, end, stop, transfer, response);
        // A server may ignore the range and send the regional file.
        const bool whole = accepted && response.status == 200 && fs::file_size(body) == size;
        if (!whole && (!accepted || !validOseaRange(response, first, end, size) || fs::file_size(body) != end - first))
            throw std::runtime_error("Invalid OSEA depth range");
        std::ifstream input(body, std::ios::binary);
        input.seekg(whole ? static_cast<std::streamoff>(first) : 0);
        std::ofstream output(target, std::ios::binary | std::ios::trunc);
        verifyBytes(input, slice.depthBytes, slice.depthSha256, stop, &output);
        output.close();
        if (!output) throw std::runtime_error("Cannot cache OSEA depth");
    } catch (...) {
        std::error_code error;
        fs::remove(body, error);
        fs::remove(target, error);
        throw;
    }
    fs::remove(body);
}

void cacheOseaDepth(const ProviderCell& cell, bool offline, std::stop_token stop,
                    const ResourceManager* resources, Priority priority, const OseaTransfer& transfer) {
    const auto& slice = *cell.osea;
    const auto& path = slice.depthPath;
    if (path.empty()) return;
    const auto verifyBody = [&](const fs::path& source) {
        if (fs::file_size(source) != slice.depthBytes) throw std::runtime_error("Incorrect OSEA depth size");
        std::ifstream stream(source, std::ios::binary);
        verifyBytes(stream, slice.depthBytes, slice.depthSha256, stop);
    };
    const auto validate = [&](const fs::path& source) {
        verifyBody(source);
        checkDepthAttribution(cell, source, stop, resources, priority);
    };
    if (offline || slice.localEvaluation) return validate(path);
    fs::create_directories(path.parent_path());
    const CacheLock lock(path.string()+".lock", stop);
    if (fs::is_regular_file(path)) {
        try { return validate(path); }
        catch (const ResourcePressure&) {
            // Admission may fail even for a valid immutable companion.
            // Do not quarantine it or re-download it under memory pressure.
            throw;
        }
        catch (const std::runtime_error&) {
            checkStop(stop);
            // A failed replacement must not leave a corrupt companion
            // masking the usable geographic pack. Only touch this cache.
            auto bad = path;
            bad += ".invalid";
            if (fs::is_regular_file(bad)) fs::remove(bad);
            fs::rename(path, bad);
        }
    }
    auto incoming = path;
    incoming += ".incoming";
    // A completed transfer is still private until its source metadata passes.
    // Keep it across decoder contention.
    const bool completed = fs::is_regular_file(fs::symlink_status(incoming));
    if (!completed) fetchDepth(slice, incoming, stop, transfer);
    try {
        if (completed) verifyBody(incoming);
        checkDepthAttribution(cell, incoming, stop, resources, priority);
    } catch (const ResourcePressure&) {
        throw;
    } catch (...) {
        fs::remove(incoming);
        throw;
    }
    commitChartDownload(incoming, path);
}

std::vector<ProviderCell> readOseaCatalogue(const fs::path& path, std::stop_token stop) {
    checkStop(stop);
    auto catalogue = osea::Catalog::open(path);
    const auto& assets = catalogue.metadata.at("assets");
    const auto hydrography = std::make_shared<const osea::Json>(
        catalogue.metadata.value("hydrography", osea::Json::object()));
    // A progressively published catalogue is usable, but a full-region
    // download must report that more packs are still pending.
    const auto progress = catalogue.metadata.find("progress");
    const bool complete = progress == catalogue.metadata.end() || progress->value("complete", true);
    std::vector<ProviderCell> cells;
    cells.reserve(catalogue.tiles.size());
    // The verified paths live for this conversion. Hash a borrowed view
    // and only split the filename for the first slice of each pack.
    std::unordered_map<std::basic_string_view<fs::path::value_type>, std::shared_ptr<const OseaPack>> packs;
    packs.reserve(assets.size());
    const auto describe = [&](const fs::path& file) -> const std::shared_ptr<const OseaPack>& {
        auto& descriptor = packs[file.native()];
        if (!descriptor) {
            const auto& asset = assets.at(file.filename().string());
            descriptor = std::make_shared<const OseaPack>(file.stem().string(), asset.at("url").get<std::string>(),
                asset.at("bytes").get<std::uint64_t>(), complete, hydrography);
        }
        return descriptor;
    };
    const bool local = catalogue.metadata.value("localEvaluation", false);
    // Index only native General and Coastal models. Never cascade a fallback
    // or borrow observations, even when a local survey is disabled.
    const auto key = [](unsigned band, const osea::Bounds& b) {
        const auto step = osea::bands.at(band - 1).step;
        return std::tuple{band, std::floor(b[0] / step), std::floor(b[1] / step)};
    };
    std::map<std::tuple<unsigned,double,double>, const osea::Tile*> models;
    if (!local) {
        for (const auto& tile : catalogue.tiles)
            if ((tile.band == 2 || tile.band == 3) && !tile.depthSha256.empty())
                models.emplace(key(tile.band, tile.bounds), &tile);
    }
    for (auto& tile : catalogue.tiles) {
        checkStop(stop);
        ProviderCell cell;
        cell.provider = ChartProvider::openseamap;
        cell.producer = osea::Producer::OpenStreetMap;
        // tileIdentity has already checked the suffix and the grid.
        cell.cell.assign(tile.id, 0, tile.id.size() - std::string_view(".osea").size());
        cell.coverage.push_back(bounds(tile.bounds));
        cell.usage = tile.band;
        cell.compilationScale = osea::bands.at(tile.band - 1).scale;
        // The public reader bounds both fields within a 128 MiB pack.
        if (!std::in_range<std::uint32_t>(tile.offset) || !std::in_range<std::uint32_t>(tile.length))
            throw std::runtime_error("OpenSeaMap slice exceeds pack limits");
        const osea::Tile* context = nullptr;
        if (tile.depthSha256.empty() && tile.band >= 3) {
            const auto it = models.find(key(oseaContextBand(tile.band), tile.bounds));
            if (it != models.end()) context = it->second;
        }
#ifndef OSEA_GERMAN_SOUNDINGS
        // Drop only the point-survey reference, before cache lookup or scheduling.
        if (tile.depthSource=="PANGAEA.898407") {
            tile.depthSha256.clear();
            tile.depthBytes=0;
            tile.depthSource.clear();
            tile.depthDatum.clear();
        }
#endif
        const auto& depth = context ? *context : tile;
        auto slice = std::make_shared<OseaSlice>(static_cast<std::uint32_t>(tile.offset),
            static_cast<std::uint32_t>(tile.length), tile.featureCount.value(), binaryDigest(tile.sha256),
            describe(tile.file), bounds(tile.display), tile.viewMask, depth.depthSha256, depth.depthBytes,
            depth.depthSha256.empty() ? fs::path{} : path.parent_path() / "packages" / (depth.depthSha256+".depth.pack"),
            local, depth.depthSource, depth.depthDatum);
        if (context) slice->depthTile = context->id;
        // A private evaluation keeps each companion in a file of its own.
        if (!depth.depthSha256.empty() && assets.contains(depth.depthFile.filename().string())) {
            slice->depthPack = describe(depth.depthFile);
            slice->depthOffset = depth.depthOffset;
        }
        cell.osea = std::move(slice);
        cells.push_back(std::move(cell));
    }
    return cells;
}

std::string oseaPreview(const ProviderCatalogue& catalogue, const ChartViewport& viewport, std::stop_token stop) {
    if (viewport.maxUsageBand < 3 || !viewport.center) return {};
    const auto [x, y] = *viewport.center;
    const ProviderCell* best = nullptr;
    for (const auto& [id, cell] : catalogue) {
        checkStop(stop);
        // A small General tile can share a regional pack with many other
        // charts. Bound both compilation and transfer cost independently.
        if (!cell.osea || cell.usage > 2 || cell.osea->length > (1U << 20) ||
            cell.downloadBytes() > (12U << 20)) continue;
        const auto& b = cell.coverage.front();
        if (x < b.west || x >= b.east || y < b.south || y >= b.north) continue;
        if (!best || cell.usage > best->usage) best = &cell;
    }
    return best ? best->id() : std::string{};
}

unsigned oseaViewportBand(unsigned usage) {
    return std::min<unsigned>(usage, osea::bands.size());
}

OseaReadAhead oseaReadAhead(const ProviderCatalogue& catalogue, const fs::path& cache,
                            const ChartViewport& viewport, unsigned prefetchNm, std::stop_token stop,
                            ChartMotion motion, bool online) {
    if (!prefetchNm || !viewport.maxUsageBand || viewport.maxUsageBand > 6) return {};
    const auto band = oseaViewportBand(viewport.maxUsageBand);
    const auto& a = viewport.area;
    const Bounds view{a.west, a.south, a.east < a.west ? a.east + 360 : a.east, a.north};
    const auto step = osea::bands[band - 1].step;
    const Bounds ring{view.west - step, view.south - step, view.east + step, view.north + step};
    std::vector<ChartInventoryCell> candidates;
    for (const auto& [id, cell] : catalogue) {
        checkStop(stop);
        if (!cell.osea || cell.usage + 1 < band || cell.usage > band + 1) continue;
        const auto& box = cell.coverage.front();
        if (cell.usage == band) {
            if (!providerCoverageIntersects(box, ring) || providerCoverageIntersects(box, view) ||
                providerCoverageIntersects(cell.osea->display, view)) continue;
        } else if (!providerCoverageIntersects(box, view)) continue;
        candidates.emplace_back(cell.inventoryCell(cache));
    }
    auto local = viewport;
    local.maxUsageBand = band;
    const auto ids = rankChartReadAhead(local, candidates, prefetchNm, motion, stop);
    OseaReadAhead result;
    const auto center = viewport.center ? Point{viewport.center->first, viewport.center->second} : view.center();
    for (const auto& id : ids) {
        checkStop(stop);
        const auto& cell = catalogue.at(id);
        std::error_code error;
        const auto package = providerPackagePath(cache, cell);
        if (!fs::is_regular_file(package, error) && !cachedOseaSlice(package, cell, stop) &&
            !packedChart(id, cell.completeVersion())) {
            // No speculative transfers at rest. Limit a directional prediction
            // to one new pack even when several neighbouring tiles share it.
            const auto& box = cell.coverage.front();
            const auto dx = std::clamp(center.x, box.west, box.east) - center.x;
            const auto dy = std::clamp(center.y, box.south, box.north) - center.y;
            const bool predicted = motion.zoom ? int(cell.usage) == int(band) + motion.zoom :
                cell.usage == band &&
                dx * motion.east * std::cos(center.y * std::numbers::pi / 180.0) + dy * motion.north > 0;
            if (!online || !predicted || cell.osea->length > (32U << 20) ||
                (!result.downloadPack.empty() && result.downloadPack != cell.archiveId())) continue;
            result.downloadPack = cell.archiveId();
        }
        result.cells.push_back(id);
        if (result.cells.size() == 4) break;
    }
    return result;
}

void validateOseaPack(const fs::path& path, const ProviderCell& cell, std::stop_token stop) {
    if (fs::file_size(path) != cell.downloadBytes()) throw std::runtime_error("Incorrect OpenSeaMap pack length");
    std::ifstream input(path, std::ios::binary);
    verifyBytes(input, cell.downloadBytes(), cell.archiveId(), stop);
}

// The caller holds the exclusive pack lock. A partial container never has
// the complete pack name. A slice is present iff its digest matches, even
// after an interrupted write. Both logical detail views share that digest.
static bool cachedRange(const fs::path& pack, const OseaSlice& slice, std::stop_token stop) {
    std::ifstream input(pack.string() + ".ranges", std::ios::binary);
    if (!input || !input.seekg(slice.offset)) return false;
    try {
        verifyBytes(input, slice.length, hexDigest(slice.digest), stop);
        return true;
    } catch (const std::runtime_error&) {
        checkStop(stop);
        return false;
    }
}

bool cachedOseaSlice(const fs::path& pack, const ProviderCell& cell, std::stop_token stop) {
    return cell.osea && cachedRange(pack, *cell.osea, stop);
}

bool cachedOseaSource(const fs::path& pack, const OseaSlice& slice, std::stop_token stop) {
    // extractOseaTile opens the full archive first when present.
    std::error_code error;
    if (fs::exists(pack, error))
        return slice.pack && fs::is_regular_file(pack, error) &&
               fs::file_size(pack, error) == slice.pack->bytes && !error;
    return !error && cachedRange(pack, slice, stop);
}

bool validOseaRange(const HttpFetchResult& response, std::uint64_t first,
                    std::uint64_t end, std::uint64_t size) {
    return first < end && end <= size && response.status == 206 && response.bytes == end-first &&
        (response.contentLength < 0 || std::uint64_t(response.contentLength) == end-first) &&
        response.contentRange == "bytes " + std::to_string(first) + "-" + std::to_string(end-1) +
                                 "/" + std::to_string(size);
}

bool fetchOseaRange(const fs::path& pack, const fs::path& incoming,
                    const ProviderCell& cell, std::vector<const ProviderCell*> nearby, std::stop_token stop,
                    const OseaTransfer& transfer) {
    const auto size = cell.downloadBytes();
    std::uint64_t first = cell.osea->offset, end = first + cell.osea->length;
    std::vector<const ProviderCell*> slices{&cell};
    std::ranges::sort(nearby, {}, [](auto c) { return c->osea->offset; });
    for (auto other : nearby) {
        const auto offset = other->osea->offset;
        if (offset < end || other->archiveId() != cell.archiveId()) continue;
        if (offset-end > 16384 || offset+other->osea->length-first > 2*1024*1024) break;
        if (cachedOseaSlice(pack, *other, stop)) break;
        slices.push_back(other);
        end = std::uint64_t(offset) + other->osea->length;
    }
    if (end > size || end-first >= size*3/5) return false;
    HttpFetchResult response;
    if (!requestRange(*cell.osea->pack, incoming, first, end, stop, transfer, response)) return false;
    if (response.status == 200) {
        validateOseaPack(incoming, cell, stop);
        commitChartDownload(incoming, pack);
        return true;
    }
    if (!validOseaRange(response, first, end, size) || fs::file_size(incoming) != end-first)
        throw std::runtime_error("Invalid OSEA Content-Range");
    std::ifstream input(incoming, std::ios::binary);
    for (auto c : slices) {
        input.seekg(c->osea->offset-first);
        verifyBytes(input, c->osea->length, hexDigest(c->osea->digest), stop);
    }
    const auto partial = pack.string() + ".ranges";
    if (!fs::exists(partial)) std::ofstream(partial, std::ios::binary).close();
    std::fstream output(partial, std::ios::binary|std::ios::in|std::ios::out);
    for (auto c : slices) {
        input.seekg(c->osea->offset-first);
        output.seekp(c->osea->offset);
        verifyBytes(input, c->osea->length, hexDigest(c->osea->digest), stop, &output);
    }
    output.close();
    if (!output) throw std::runtime_error("Cannot cache OSEA range");
    input.close();
    fs::remove(incoming);
    return true;
}

ProviderCell extractOseaTile(const fs::path& pack, const ProviderCell& cell, const fs::path& target,
                             std::stop_token stop, const ResourceManager* resources) {
    if (!cell.osea) throw std::runtime_error("Missing OpenSeaMap tile descriptor");
    const auto& slice = *cell.osea;
    std::ifstream in(fs::exists(pack) ? pack : fs::path(pack.string() + ".ranges"), std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open cached OpenSeaMap archive or range");
    if (!in.seekg(slice.offset)) throw std::runtime_error("Cannot seek to cached OpenSeaMap tile");
    std::ofstream out(target, std::ios::binary);
    verifyBytes(in, slice.length, hexDigest(cell.osea->digest), stop, &out);
    out.close();
    if (!out || fs::file_size(target) != slice.length) throw std::runtime_error("Incomplete OpenSeaMap tile");

    // Check the catalog count at the common extraction boundary for chart
    // preparation and the offline verifier. Only read the frame directory.
    auto tile = osea::tileIdentity(cell.cell + ".osea");
    tile.file = target;
    tile.featureCount = slice.featureCount;
    tile.viewMask = slice.viewMask;
    osea::Query directory;
    directory.features = directory.surfaces = false;
    osea::read(tile, directory, {}, {}, stop);
    auto companion = target;
    companion.replace_extension(".oh7");
    // Never keep a companion from a previous use of this staging path.
    if (companion == target) throw std::runtime_error("Invalid OSEA staging path");
    fs::remove(companion);
    if (slice.depthSha256.empty()) return cell;
    auto staged = cell;
    auto layers = std::make_shared<OseaSlice>(slice);
    layers->depthPath.clear();
    staged.osea = layers;
    {
        const auto depth = pack.parent_path() / (slice.depthSha256 + ".depth.pack");
        if (!fs::is_regular_file(depth)) return staged;
        if (fs::file_size(depth) != slice.depthBytes) throw std::runtime_error("Bad OSEA depth pack length");
        std::ifstream source(depth, std::ios::binary);
        std::error_code error;
        if (!fs::is_symlink(depth)) fs::create_hard_link(depth, companion, error);
        else throw std::runtime_error("Unexpected OSEA depth symlink");
        try {
            if (!error) {
                std::ifstream linked(companion, std::ios::binary);
                verifyBytes(linked, slice.depthBytes, slice.depthSha256, stop);
            } else {
                // FAT and cross-volume staging cannot share inodes.
                std::ofstream output(companion, std::ios::binary);
                verifyBytes(source, slice.depthBytes, slice.depthSha256, stop, &output);
                output.close();
                if (!output) throw std::runtime_error("Incomplete OSEA depth pack");
            }
            checkDepthAttribution(cell, companion, stop, resources, currentJobPriority());
        } catch (const ResourcePressure&) {
            // The staged geography keeps its own fingerprint. A later
            // refinement can retry the immutable companion independently.
            fs::remove(companion);
            checkStop(stop);
            return staged;
        } catch (...) {
            fs::remove(companion, error);
            throw;
        }
    }
    layers->depthPath = companion;
    return staged;
}

} // namespace chart
