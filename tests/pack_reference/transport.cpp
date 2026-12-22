// Replay the Linux reference artifact through the production download and
// activation code. Only the HTTPS transport is substituted in this executable.
#include "downloader/http_fetch.hpp"
#include "packs/manager.hpp"
#include <nlohmann/json.hpp>
#include <array>
#include "sqlite/sqlite.hpp"
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>

namespace fs=std::filesystem;
using nlohmann::json;
namespace {
constexpr std::string_view origin="https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/";
json manifest, extras=json::array();
int bodies{}, catalogues{}, resumes{};
std::uint64_t transferred{};
bool interrupted{}, corrupted{};

void check(bool ok,const char* message) {
    if(!ok) throw std::runtime_error(message);
}
std::string execute(const std::vector<std::string>& args,bool success=true) {
    std::ostringstream out;
    if((bbn::packs::run(args,out)==0)!=success) throw std::runtime_error("Unexpected management result "+out.str());
    return out.str();
}
}

namespace chart {
void fetchHttps(const std::string& url,const fs::path& path,std::uint64_t limit,
                std::stop_token,long,const char*) {
    check(url==std::string(origin)+"catalog-v1/catalog.json","Unexpected catalogue origin");
    ++catalogues;
    auto rows=extras;
    rows.push_back(manifest);
    const auto data=json{{"version",1},{"packs",rows}}.dump();
    check(data.size()<limit,"Catalogue limit");
    std::ofstream(path)<<data;
}

void fetchHttps(const std::string& url,const fs::path& path,std::uint64_t limit,
                std::stop_token,const HttpFetchOptions& options,HttpFetchResult&) {
    ++bodies;
    const auto name=url.substr(url.rfind('/')+1);
    check(url==std::string(origin)+"noaa-east-v1-ci-1/"+name,"Unexpected volume origin");
    check(name.starts_with("noaa-east.bbnpak.") && name.size()==20,"Invalid part name");
    const auto file=fs::path("reference")/name;
    check(fs::file_size(file)==limit && options.identityEncoding && options.onWrite,"Incorrect transfer bounds");
    std::ifstream in(file,std::ios::binary);
    if(options.resumeFrom) {
        ++resumes;
        check(options.resumeFrom==357 && fs::file_size(path)==357,"Bad range retry");
        in.seekg(357);
    }
    std::ofstream output(path,std::ios::binary | (options.resumeFrom?std::ios::app:std::ios::trunc));
    std::array<char,357> block;
    while(in) {
        in.read(block.data(),block.size());
        auto n=in.gcount();
        if(!n) break;
        if(!corrupted && name.ends_with(".002")) {
            block[0]^=1;
            corrupted=true;
        }
        output.write(block.data(),n);
        options.onWrite(block.data(),n);
        transferred+=n;
        if(!interrupted) {
            interrupted=true;
            throw RetryableDownloadError("Interrupted test volume");
        }
    }
}
}

int main() try {
    const fs::path root="transport-test";
    check(!fs::exists(root),"Use a fresh test directory");
    manifest=json::parse(std::ifstream("reference/noaa-east.manifest.json"));
    bbn::packs::configure(root,nullptr);
    execute({"--download-pack","noaa-east","--offline"},false);
    check(!catalogues && !bodies,"Offline command contacted the network");
    execute({"--download-packs-bbox","-74.2,40.6,-74,40.8","--dry-run"});
    check(catalogues==1 && !bodies,"Dry run downloaded chart files");
    const auto terms=execute({"--download-pack-region","noaa-east"},false);
    check(!bodies && terms.find("USER AGREEMENT")!=std::string::npos &&
          terms.find("charts.noaa.gov/ENCs/ENCs.shtml")!=std::string::npos,"Missing pre-download NOAA agreement");
    execute({"--download-pack-region","noaa-east","--accept-noaa-enc"});
    check(resumes==1 && corrupted && bodies==int(manifest.at("volumes").size())+2,"Retry count mismatch");
    const auto expected=manifest.at("compressed_size").get<std::uint64_t>()+
                        manifest.at("volumes").at(1).at("size").get<std::uint64_t>();
    check(transferred==expected,"Resumed transfer copied bytes twice");
    execute({"--verify-packs","--offline"});
    execute({"--update-packs"});
    check(catalogues==4 && transferred==expected,"Unchanged revision downloaded twice");
    execute({"--remove-pack","noaa-east","--offline"});
    check(!fs::exists(root/"noaa-east/ci-1"),"Removal failed");
    auto originalCoverage=manifest.at("coverage");
    auto& rings=manifest["coverage"]["coordinates"];
    rings=json::parse(R"([[[[0,0],[10,0],[0,10],[0,0]],[[1,1],[1,3],[3,3],[3,1],[1,1]]]])");
    auto box=[](std::string xy,bool hit) {
        execute({"--download-packs-bbox",xy,"--dry-run"},hit);
    };
    box("8,8,9,9",false);   // inside the envelope, outside the triangle
    box("2,2,2.1,2.1",false); // inside a hole
    box("2,2,3,3",true);    // touches the hole boundary
    box("4,4,4.1,4.1",true);
    box("4,5,9,6",true);    // crosses an edge without enclosing its vertices
    execute({"--download-packs-radius","6,6,80","--dry-run"},false);
    execute({"--download-packs-radius","6,6,90","--dry-run"});
    rings=json::parse(R"([[[[-180,2],[-179,2],[-179,3],[-180,3],[-180,2]]]])");
    box("179,2.2,-179.8,2.4",true);
    execute({"--download-packs-radius","179.9,2.5,10","--dry-run"});
    rings[0][0].erase(4);
    box("179,2.2,-179.8,2.4",false);
    manifest["coverage"]=originalCoverage;
    // A multi-panel sheet is one inventory identity. Never let a duplicate
    // or a provider mismatch stand in for an expected chart.
    manifest.update(json{{"id","brazil-raster"},{"provider","brazil"},{"type","virtual"},
                         {"operation","brazil-raster"},{"file_count",0},{"installed_size",0},
                         {"compressed_size",0},{"volumes",json::array()},{"indexed_sheets",2},
                         {"indexed_footprints",3},{"indexed_ids",json::array({"brasil:1","brasil:10"})},
                         {"download_bytes",247737112},{"installed_bytes",nullptr}});
    const std::vector<std::string> plan{"--download-pack","brazil-raster","--dry-run"};
    auto summary=execute(plan);
    check(summary.find("Bytes: download 247737112, install 587202560, temporary 834939672")!=std::string::npos,
          "Virtual provider costs missing from space checks");
    auto relief=json::parse(std::ifstream("reference/noaa-east.manifest.json"));
    relief.erase("terrain");
    relief.update(json{{"id","latam-3d"},{"region","latam"},{"provider","latam"},
                       {"collection","latam"},{"type","terrain"},{"terrain_schema",3},
                       {"coverage",json::parse(R"({"type":"MultiPolygon","coordinates":[[[[-73,-35],[-70,-35],[-70,-32],[-73,-32],[-73,-35]]]]})")}});
    for (auto& part:relief["volumes"]) part["name"].get_ref<std::string&>().replace(0,9,"latam-3d");
    manifest["terrain"]="latam-3d";
    auto peru=manifest;
    peru.update(json{{"id","peru-raster"},{"provider","peru"},{"operation","peru-raster"},
                     {"indexed_ids",json::array({"peru:1","peru:10"})}});
    extras=json::array({peru,relief});
    const auto combined=execute({"--download-pack","brazil-raster","--download-pack","peru-raster","--with-3d","--dry-run"});
    check(combined.find("latam-3d installed")!=std::string::npos &&
          combined.find("latam-3d installed")==combined.rfind("latam-3d installed"),"Shared terrain duplicated or omitted");
    check(execute({"--download-packs-bbox","-72,-34,-71,-33","--with-3d","--dry-run"}).find("latam-3d installed")!=std::string::npos,
          "Chile terrain selection failed");
    extras.clear();
    manifest["installed_bytes"]=700000000;
    check(execute(plan).find("install 700000000, temporary 947737112")!=std::string::npos,
          "Larger provider estimate ignored");
    manifest["download_bytes"]=-1;
    execute(plan,false);
    manifest["download_bytes"]=247737112;
    bbn::packs::configure(root,[](const std::string&,const fs::path& stage,std::ostream&,std::stop_token) {
        auto db=sqlite::open(reinterpret_cast<const char*>((stage/"chart-inventory.sqlite").u8string().c_str()),
                             SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),R"(
            PRAGMA user_version=5;
            CREATE TABLE head(collection,identity,active);
            CREATE TABLE revision(id,generation_manifest);
            INSERT INTO head VALUES('installed','brasil:1',1),('installed','brasil:10',2);
            INSERT INTO revision VALUES(1,'one/raster.manifest'),(2,'ten/raster.manifest');
        )");
        for (auto sheet:{"one","ten"}) {
            fs::create_directories(stage/sheet/"source");
            std::ofstream(stage/sheet/"raster.manifest")<<sheet;
            std::ofstream(stage/sheet/"source"/"panel.KaP")<<"original";
        }
    });
    execute({"--download-pack","brazil-raster"});
    const std::vector<std::string> verify{"--offline","--verify-pack","brazil-raster"};
    execute(verify);
    const auto panel=root/"brazil-raster/ci-1/ten/source/panel.KaP";
    const auto generation=panel.parent_path().parent_path()/"raster.manifest";
    fs::resize_file(generation,0);
    execute(verify,false);
    std::ofstream(generation)<<"ten";
    execute(verify);
    std::ofstream(panel)<<"modified";
    execute(verify,false);
    fs::remove(panel);
    execute(verify,false);
    execute({"--remove-pack","brazil-raster","--offline"});
    manifest["indexed_sheets"]=3;
    execute(plan,false);
    manifest["indexed_sheets"]=2;
    manifest["indexed_ids"][1]="brasil:1";
    execute(plan,false);
    manifest["indexed_ids"][1]="peru:10";
    execute(plan,false);
    manifest=json::parse(std::ifstream("reference/tides-currents.manifest.json"));
    manifest["valid_from"]=100;
    manifest["expires"]=101;
    const auto before=bodies;
    check(execute({"--list-packs"}).find("offered predictions expired")!=std::string::npos,
          "Stale prediction catalogue not flagged");
    execute({"--download-pack","tides-currents"},false);
    check(bodies==before,"Downloaded expired predictions");
    manifest["expires"]=100;
    execute({"--list-packs"},false);
    std::cout<<"Catalogue replay, range recovery, checksum retry, offline verification and removal passed\n";
} catch(const std::exception& e) {
    std::cerr<<e.what()<<'\n';
    return 1;
}
