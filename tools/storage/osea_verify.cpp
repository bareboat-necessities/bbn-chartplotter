// Copyright (c) 2026 Mikhail Grushinskiy
// Run on a local catalog with its immutable packs in the same directory.
#include "downloader/osea_catalog.hpp"
#include "enc/feature_model_codec.hpp"
#include "enc/osea.hpp"

#include <openssl/evp.h>

#include <array>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>

namespace {
namespace fs = std::filesystem;
using namespace chart;

struct Workspace {
    fs::path root;
    Workspace() {
        auto pattern = (fs::temp_directory_path() / "osea-check-XXXXXX").string();
        if (!::mkdtemp(pattern.data())) throw std::runtime_error("Cannot stage tile");
        root = std::move(pattern);
    }
    Workspace(const Workspace&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    ~Workspace() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};

void verifyCell(const ProviderCell& cell, const fs::path& path) {
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1)
        throw std::runtime_error("Cannot initialize SHA-256");
    std::size_t count{};
    feature_model_codec::ModelWriter writer;
    const auto metadata = readOseaRecords(path, [&](const ChartFeature& f) {
        writer.clear();
        writer.byte(static_cast<std::uint8_t>(f.kind));
        writer.string(f.sourceId);
        writer.string(f.type);
        writer.string(f.sourceType);
        writer.string(f.conversion);
        writer.list(f.links, [&](const FeatureLink& link) {
            writer.byte(static_cast<std::uint8_t>(link.kind));
            writer.string(link.targetLayer);
            writer.string(link.targetId);
            writer.string(link.association);
            writer.string(link.role);
        });
        feature_model_codec::writeFeatureModel(writer, f);
        writer.bytes(f.geometry);
        const auto& bytes = writer.data();
        if (EVP_DigestUpdate(hash.get(), bytes.data(), bytes.size()) != 1)
            throw std::runtime_error("Cannot hash chart model");
        ++count;
    }, {}, {}, cell.osea->depthTile);
    if (metadata.cell != cell.cell || metadata.usageBand != cell.usage ||
        metadata.compilationScale != cell.compilationScale || !count)
        throw std::runtime_error("Inconsistent chart metadata for " + cell.id());
    std::array<unsigned char, 32> sha{};
    unsigned length{};
    if (EVP_DigestFinal_ex(hash.get(), sha.data(), &length) != 1 || length != sha.size())
        throw std::runtime_error("Cannot finalize chart hash");
    std::cout << cell.id() << '\t' << std::dec << count << '\t';
    for (auto b : sha) std::cout << std::hex << std::setfill('0') << std::setw(2) << unsigned(b);
    std::cout << '\n';
}

// Depths of several cells share one file. Copy one range from the local file
// as the content network would.
OseaTransfer localRange(const fs::path& directory) {
    return [directory](const std::string& url, const fs::path& target, std::uint64_t limit, std::stop_token,
                       const HttpFetchOptions& options, HttpFetchResult& response) {
        const auto file = directory / url.substr(url.rfind('/') + 1);
        const auto dash = options.range.find('-');
        const auto first = std::stoull(options.range.substr(0, dash)), last = std::stoull(options.range.substr(dash + 1));
        if (fs::file_size(file) != limit) throw std::runtime_error("Incorrect size of " + file.string());
        std::string bytes(last - first + 1, '\0');
        std::ifstream input(file, std::ios::binary);
        input.seekg(static_cast<std::streamoff>(first));
        input.read(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        std::ofstream output(target, std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!input || !output.flush()) throw std::runtime_error("Cannot copy a range of " + file.string());
        response.status = 206;
        response.bytes = bytes.size();
        response.contentRange = "bytes " + options.range + "/" + std::to_string(limit);
    };
}
} // namespace

int main(int argc, char** argv) try {
    if (argc != 2) throw std::runtime_error("Usage: osea-product-check PATH/TO/charts.json.zst");
    const fs::path index(argv[1]);
    const Workspace stage;
    std::set<std::string> packs;
    std::set<unsigned> bands;
    for (const auto& cell : readOseaCatalogue(index, {})) {
        const auto pack = index.parent_path() / (cell.archiveId() + ".pack");
        if (packs.insert(cell.archiveId()).second) validateOseaPack(pack, cell, {});
        cacheOseaDepth(cell, false, {}, nullptr, Priority::nearbyChart, localRange(index.parent_path()));
        // Extraction looks for depths beside the pack.
        const auto depth = index.parent_path() / cell.osea->depthPath.filename();
        if (!cell.osea->depthPath.empty() && !fs::exists(depth)) fs::create_hard_link(cell.osea->depthPath, depth);
        const auto file = stage.root / (cell.cell + ".osea");
        extractOseaTile(pack, cell, file, {});
        if (!cell.osea->depthSha256.empty() && !fs::is_regular_file(fs::path(file).replace_extension(".oh7")))
            throw std::runtime_error("Missing OSEA supplement for " + cell.id());
        verifyCell(cell, file);
        fs::remove(file);
        bands.insert(cell.usage);
    }
    if (bands != std::set<unsigned>{1, 2, 3, 4, 5} || !std::cout.flush()) throw std::runtime_error("Incomplete five-band report");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
