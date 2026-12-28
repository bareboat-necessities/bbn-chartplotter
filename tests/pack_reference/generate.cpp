// Linux-only CI producer. The four consumers download one identical artifact.
#include "../../src/packs/noaa_agreement.hpp"
#include <nlohmann/json.hpp>
#include <osea/hydro.hpp>
#include <osea/reader.hpp>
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

// An isolated OSEA attachment, outside the four installable test packs.
// Exercise every Dutch registry identity with synthetic contours only.
void dutchDepth(const fs::path& dir) {
    namespace h = osea::hydro;
    struct Rule { const char *dataset, *datum, *digest; };
    constexpr Rule sources[]{
        {"nl-rws-nn-waddenzee-nap","NAP","f3ec518de5bf403856900be0f36815c0b1d7f3490e2a1719ac465b97942c87bb"},
        {"nl-rws-wnn-n-nap","NAP","8c382bbcd00c92524ccf672921b0f25828388b8e81815fb3bece14d0789bf527"},
        {"nl-rws-zd-zeetoegangsgeul-ijmuiden-lat","LAT","6a176dcbafbbed7da1b96373be41a5d564c2bb72b94df75ae88c6d1662cfc8f7"},
        {"nl-rws-zd-zeetoegangsgeul-rotterdam-lat","LAT","df220cb5cc3ef6a60346739d30bd45c15a39851cfe79447f5d351acb17185e1d"},
        {"nl-rws-zd-zuid-nap","NAP","893222dd5051262c1fb34fb8817e6d38dc052f122b39bc19c5e0c009440c4089"},
    };
    fs::create_directories(dir);
    const auto tile = osea::tileIdentity("b4_40000000_520000000.osea");
    Json registry, origins;
    h::Bytes payload;
    for (const auto& rule : sources) {
        auto& meta = registry[rule.dataset];
        meta = {{"dataset",rule.dataset}, {"datum",rule.datum}, {"sha256",rule.digest},
                {"processingSha256",std::string(64,'a')}, {"kind","modeled"}, {"units","m"},
                {"source","Synthetic CI"}, {"survey","None"}, {"quality","Synthetic"}, {"factor",1},
                {"navigationSuitable",false}, {"restrictions","Test only"}};
        h::Shape line;
        line.attributes = {{"layer","DEPCNT"},{"VALDCO","10"}};
        line.paths = {{{40000001,520000001},{40000002,520000002}}};
        const auto bytes = h::encode({meta, {}, {line}});
        h::varint(payload,bytes.size());
        payload.insert(payload.end(),bytes.begin(),bytes.end());
        origins[rule.dataset] = rule.datum;
    }
    const auto temp = dir / "test.bin";
    std::ofstream output(temp,std::ios::binary);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output.write(reinterpret_cast<const char*>(payload.data()),payload.size());
    output.close();
    const auto hash = checksum(temp);
    fs::rename(temp,dir/(hash+".depth.pack"));
    const std::string placeholder(64,'0');
    const auto name = placeholder+".pack";
    const std::string releases = "https://github.com/bareboat-necessities/osm-chart-tiles/releases/download/";
    const Json asset = {{"band",4},{"bytes",64},{"sha256",placeholder}};
    const Json depth = {{"bytes",payload.size()},{"sha256",hash},{"sources",origins}};
    const Json row = {{"id",tile.id},{"pack",name},{"length",64},{"offset",0},{"display",tile.bounds},
                      {"sha256",placeholder},{"features",{0,0}},{"depth",depth}};
    const Json catalog = {{"format",7},{"schema",7},{"coveragePolicy",3},{"bands",osea::bandTable()},
                          {"releases",{{"charts",releases+"tiles-europe-v7-"},{"catalog",releases+"tiles-europe-catalog-v7/"}}},
                          {"assets",{{name,asset}}},{"tiles",Json::array({row})},{"hydrography",registry}};
    output.open(dir/"catalog.json");
    output << catalog;
    output.close();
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
        {"revision", "ci-1"}, {"generator", environment("GITHUB_SHA")}, {"compatibility", "bbn-cache-5"},
        {"portrayal_catalogue", "33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c"},
        {"sources", {{"synthetic", id}}}, {"attribution", "Generated test cells only"},
        {"terrain_schema", 3}, {"feature_schema", 11}, {"inventory_schema", 5}, {"chart_count", meshes}, {"mesh_format", "enc-pages-18"},
        {"safety_profile", {{"shallow_contour", 5}, {"safety_depth", 30}, {"safety_contour", 30}, {"deep_contour", 30}}}
    });
    if (id=="noaa-east" || id=="noaa-east-3d")
        meta["sources"]["noaa"]={{"terms_url",chart_api::packs::noaaAgreementUrl},
                                 {"terms_sha256",chart_api::packs::noaaAgreementSha256}};
    if (id=="noaa-east-3d") {
        meta["terrain_tiles"]=5;
        meta["maximum_zoom"]=1;
        meta["tiles_per_zoom"]={1,4};
        meta["terrain_index_sha256"]=checksum(cache/"normalized-terrain-v5"/"runs.txt");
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
    else if (argc == 3 && std::string_view(argv[1]) == "depth") dutchDepth(argv[2]);
    else throw std::runtime_error("Expected metadata CATALOG CACHE OUTPUT ID, verify DIRECTORY ID or depth DIRECTORY");
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
