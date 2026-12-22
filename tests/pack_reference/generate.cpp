// Linux-only CI producer. The four consumers download one identical artifact.
#include "../../src/packs/noaa_agreement.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#if !defined(__linux__) || !defined(__x86_64__)
#error "Reference pack generation requires Linux amd64"
#endif

namespace fs = std::filesystem;
using Json = nlohmann::json;

std::string environment(const char* key) {
    const auto* value = std::getenv(key);
    if (!value || !*value) throw std::runtime_error(std::string("Missing ") + key);
    return value;
}

std::string checksum(const fs::path& file) {
    // The test deliberately splits volumes every 8 KiB.
    if (fs::file_size(file) > 1024 * 1024) throw std::runtime_error("Oversized reference input");
    std::ifstream input(file, std::ios::binary);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    std::string data(fs::file_size(file), '\0');
    input.read(data.data(), data.size());
    std::array<unsigned char, 32> digest{};
    if (EVP_Q_digest(nullptr, "SHA256", nullptr, data.data(), data.size(), digest.data(), nullptr) != 1)
        throw std::runtime_error("SHA-256 failed");
    std::ostringstream hex;
    for (auto byte : digest) hex << std::hex << std::setw(2) << std::setfill('0') << unsigned(byte);
    return hex.str();
}

void metadata(const fs::path& catalog, const fs::path& cache, const fs::path& target, const std::string& id) {
    // Discard the test producer's uncompressed inputs, leases and staging locks.
    fs::remove_all(cache / "fingerprints"); // Per-host stat memoization is not part of the export.
    std::vector<fs::path> temporary;
    unsigned meshes = 0;
    for (const auto& entry : fs::recursive_directory_iterator(cache)) {
        if (!entry.is_regular_file()) continue;
        const auto ext = entry.path().extension();
        if (ext == ".mesh") ++meshes;
        if (ext == ".000" || ext == ".lease" || ext == ".lock") temporary.push_back(entry.path());
    }
    if (id=="noaa-east" && meshes != 127) throw std::runtime_error("Expected 127 synthetic S-57 meshes");
    for (const auto& path : temporary) fs::remove(path);
    auto packs = Json::parse(std::ifstream(catalog)).at("packs");
    auto found = std::find_if(packs.begin(), packs.end(), [&](const auto& item){ return item.at("id") == id; });
    if (found == packs.end()) throw std::runtime_error("Missing pack definition");
    auto meta = *found;
    meta.update(Json{
        {"revision", "ci-1"}, {"generator", environment("GITHUB_SHA")}, {"compatibility", "bbn-cache-1"},
        {"portrayal_catalogue", "33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c"},
        {"sources", {{"synthetic", id}}}, {"attribution", "Generated test cells only"},
        {"terrain_schema", 3}, {"feature_schema", 11}, {"inventory_schema", 5}, {"chart_count", meshes}, {"mesh_format", "enc-pages-16"},
        {"safety_profile", {{"shallow_contour", 5}, {"safety_depth", 30}, {"safety_contour", 30}, {"deep_contour", 30}}}
    });
    if (id=="noaa-east" || id=="noaa-east-3d")
        meta["sources"]["noaa"]={{"terms_url",bbn::packs::noaaAgreementUrl},
                                 {"terms_sha256",bbn::packs::noaaAgreementSha256}};
    if (id=="noaa-east-3d") {
        meta["terrain_tiles"]=5;
        meta["maximum_zoom"]=1;
        meta["tiles_per_zoom"]={1,4};
        meta["terrain_index_sha256"]=checksum(cache/"normalized-terrain-v3"/"runs.txt");
    }
    std::ofstream output(target);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << meta;
    output.close();
}

void verify(const fs::path& target, const std::string& id) {
    const auto path = target / (id + ".manifest.json");
    const auto digest = checksum(path);
    const auto meta = Json::parse(std::ifstream(path));
    const auto& parts = meta.at("volumes");
    if (!parts.is_array() || parts.empty() || meta.at("generator") != environment("GITHUB_SHA") ||
        (id=="noaa-east" && (meta.at("chart_count")!=127 || parts.size()<2)) || meta.at("portable") != true)
        throw std::runtime_error("Expected a complete multipart reference pack");
    std::uint64_t bytes = 0;
    unsigned index = 0;
    for (const auto& part : parts) {
        std::ostringstream name;
        name << id << ".bbnpak." << std::setw(3) << std::setfill('0') << ++index;
        const auto file = target / name.str();
        const auto size = fs::file_size(file);
        if (part.at("name") != name.str() || size == 0 || size > 8192 || part.at("size") != size ||
            part.at("sha256") != checksum(file))
            throw std::runtime_error("Invalid reference volume " + name.str());
        std::cout << name.str() << ' ' << part.at("sha256") << '\n';
        bytes += size;
    }
    if (bytes != meta.at("compressed_size")) throw std::runtime_error("Incorrect compressed size");
    std::cout << "manifest SHA-256 " << digest << " files " << meta.at("file_count")
              << " bytes " << bytes << " installed " << meta.at("installed_size") << '\n';
    std::ofstream output(environment("GITHUB_OUTPUT"), std::ios::app);
    output.exceptions(std::ios::badbit | std::ios::failbit);
    output << id << "=" << digest << '\n';
    output.close();
}

int main(int argc, char** argv) try {
    if (argc == 6 && std::string_view(argv[1]) == "metadata") metadata(argv[2], argv[3], argv[4], argv[5]);
    else if (argc == 4 && std::string_view(argv[1]) == "verify") verify(argv[2], argv[3]);
    else throw std::runtime_error("Expected metadata CATALOG CACHE OUTPUT ID or verify DIRECTORY ID");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
