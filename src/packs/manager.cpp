// Copyright (c) 2026 Mikhail Grushinskiy
#include "packs/manager.hpp"
#include "packs/noaa_agreement.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/pack_roots.hpp"
#include "terrain/pack_index.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/http_fetch.hpp"
#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <zstd.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstring>
#include <numbers>
#include <fstream>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <thread>

namespace bbn::packs {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using U64 = std::uint64_t;
using sqlite::Statement;
using namespace std::chrono_literals;

constexpr auto base = "https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/";
fs::path directory;
Acquire acquireRaster{};
EnsurePortrayal ensurePortrayal;
void require(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
void check(std::stop_token stop) {
    if (stop.stop_requested()) throw chart::DownloadCanceled();
}
Json read(const fs::path& path) {
    require(fs::file_size(path) <= 8 << 20, "Oversize pack metadata");
    return Json::parse(std::ifstream(path, std::ios::binary));
}
std::string field(const Json& j, const char* key) { return j.at(key).get<std::string>(); }
U64 number(const Json& j, const char* key, U64 maximum) {
    auto& v = j.at(key);
    require(v.is_number_unsigned() && v.get<U64>() <= maximum, std::string("Invalid ") + key);
    return v.get<U64>();
}
bool token(std::string_view s) {
    return !s.empty() && s.size() <= 100 &&
        s.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-_") == s.npos;
}
bool digestText(std::string_view s) {
    return s.size() == 64 && s.find_first_not_of("0123456789abcdef") == s.npos;
}
void safePath(std::string_view s) {
    require(!s.empty() && s.size() <= 1024 && s.back() != '/', "Invalid path");
    std::string first(s.substr(0,s.find('/')));
    for (auto& c : first) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
    require(first != ".bbn-index", "Reserved verification index");
    while (!s.empty()) {
        auto part = s.substr(0,s.find('/'));
        require(!part.empty() && part.size() <= 200 && part.back() != '.' && part.back() != ' ' &&
            part.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.@+ =,-") == part.npos,
            "Unsafe pack filename");
        std::string name(part.substr(0,part.find('.')));
        while (name.ends_with(' ')) name.pop_back();
        for (auto& c : name) if (c >= 'A' && c <= 'Z') c += 'a'-'A';
        require(name != "nul" && name != "prn" && name != "aux" && name != "con" &&
            !(name.size()==4 && (name.starts_with("com") || name.starts_with("lpt")) &&
              name[3]>='0' && name[3]<='9'), "Reserved filename");
        if (s.size()==part.size()) break;
        s.remove_prefix(part.size()+1);
    }
}
std::set<std::string> rasterIdentities(const Json& m) {
    const auto& ids = m.at("indexed_ids");
    const auto count = number(m,"indexed_sheets",100000);
    const std::string prefix = m.at("id")=="brazil-raster" ? "brasil:" : "peru:";
    require(count && ids.is_array() && ids.size()==count &&
            number(m,"indexed_footprints",2000000)>=count, "Invalid raster index size");
    std::set<std::string> expected;
    for (const auto& item : ids) {
        const auto id = item.get<std::string>();
        require(id.starts_with(prefix) && id.size()>prefix.size() && id.size()<=128 &&
                expected.insert(id).second, "Invalid or duplicate raster identity");
    }
    return expected;
}
void validateCoverage(const Json& geometry) {
    const auto& polygons=geometry.at("coordinates");
    require(geometry.at("type")=="MultiPolygon" && polygons.is_array() && !polygons.empty(),
            "Missing coverage");
    for (const auto& polygon:polygons) {
        require(polygon.is_array() && !polygon.empty(),"Missing coverage exterior");
        for (const auto& ring:polygon) {
            require(ring.is_array() && ring.size()>=4 && ring.front()==ring.back(),"Open coverage ring");
            for (const auto& p:ring)
                require(p.is_array() && p.size()==2 && std::abs(p.at(0).get<double>())<=180 &&
                        std::abs(p.at(1).get<double>())<=90,"Invalid coverage coordinate");
        }
    }
}
bool expiredForecast(const Json& m) {
    if (m.at("type")!="hydro" || !m.contains("expires")) return false;
    const auto now=std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
    return now.time_since_epoch().count() >= m.at("expires").get<std::int64_t>();
}

bool needsNoaaAgreement(const Json& item) {
    return (field(item,"id").starts_with("noaa-") && item.at("type")=="vector") ||
        item.at("sources").contains("noaa");
}
void validateNoaaAgreement(const Json& m) {
    if (needsNoaaAgreement(m)) {
        require(m.at("sources").contains("noaa"),"Missing NOAA ENC agreement metadata");
        const auto& enc=m.at("sources").at("noaa");
        require(enc.is_object() && enc.value("terms_url","")==noaaAgreementUrl &&
                enc.value("terms_sha256","")==noaaAgreementSha256,
                "Changed NOAA ENC agreement. Update BBN before accessing this pack.");
    }
}
void validate(const Json& m) {
    const auto id = field(m,"id"), rev = field(m,"revision"), type = field(m,"type");
    // Regional names belong to the publisher. Only the supported readers
    // and virtual operations are fixed in the application.
    const auto provider=field(m,"provider");
    const bool regional=provider=="noaa" || provider=="osea";
    const bool raster=id=="peru-raster" || id=="brazil-raster";
    const bool relief=id.ends_with("-3d");
    const auto parent=relief ? id.substr(0,id.size()-3) : id;
    if (regional) {
        require(parent.starts_with(provider+"-") && parent.size()>provider.size()+1 &&
                !parent.ends_with("-3d") && token(field(m,"region")) && token(field(m,"collection")),
                "Invalid regional identity");
        require((type=="vector" && !relief && (!m.contains("terrain") || field(m,"terrain")==id+"-3d")) ||
                (type=="terrain" && relief && field(m,"charts")==parent),
                "Invalid regional pack pairing");
    } else {
        require((type=="virtual" && raster && field(m,"operation")==id &&
                 provider==(id=="peru-raster" ? "peru" : "brazil")) ||
                (provider=="world" && ((id=="world-shapes" && type=="shapes") ||
                                       (id=="world-3d" && type=="terrain"))) ||
                (id=="tides-currents" && type=="hydro" && provider=="hydro"),
                "Unsupported pack provider or operation");
    }
    safePath(rev);
    require(token(id) && token(rev) && m.at("format")=="bbn-pack" &&
        m.at("version")==1 && m.at("portable")==true && m.at("byte_order")=="little" &&
        m.at("feature_shards")==4 && m.at("depth_shades")==4 && m.at("compatibility")=="bbn-cache-1" &&
        !m.contains("architecture") && !m.contains("os") && !m.contains("platform") && !m.contains("gpu"), "Incompatible pack " + id);
    require(m.at("dependencies").is_array() && m.at("dependencies").empty(), "Unsupported dependencies");
    validateCoverage(m.at("coverage"));
    const auto generator=field(m,"generator");
    require(generator.size()==40 && generator.find_first_not_of("0123456789abcdef")==generator.npos &&
            !m.at("sources").empty() && !m.at("attribution").empty(),
            "Missing pack provenance");
    if (type=="vector") {
        require(m.at("feature_schema")==11 && m.at("inventory_schema")==5 &&
                chart::supportedPackMesh(field(m,"mesh_format")) &&
                m.at("safety_profile")==Json{{"shallow_contour",5},{"safety_contour",30},
                                             {"safety_depth",30},{"deep_contour",30}},
                "Unsupported vector schema or portrayal");
    }
    if (type=="hydro" && (m.contains("valid_from") || m.contains("expires"))) {
        const auto first=number(m,"valid_from",253402300799ULL);
        require(first && number(m,"expires",253402300799ULL)>first,"Invalid prediction validity window");
    }
    if (type=="terrain") require(m.at("terrain_schema")==3,"Unsupported terrain schema");
    if (id=="world-3d") {
        require(m.at("detail_max_zoom")==Json{{"low",3},{"medium",5},{"high",7},{"full",9}} &&
                m.at("maximum_zoom")==9 && m.at("tiles_per_zoom")==Json::array({1,4,16,64,256,1024,4096,16384,65536,262144}),
                "Incomplete worldwide relief hierarchy");
    }
    const auto size = number(m,"installed_size",1ULL<<40);
    const auto count = number(m,"file_count",2000000);
    const auto& parts = m.at("volumes");
    require(parts.is_array() && parts.size() <= 999 && digestText(field(m,"content_sha256")), "Invalid volumes");
    U64 bytes=0;
    int i=0;
    for (const auto& part : parts) {
        std::ostringstream expected;
        expected << id << ".bbnpak." << std::setfill('0') << std::setw(3) << ++i;
        auto n = number(part,"size",1800ULL<<20);
        require(n && part.at("name")==expected.str() && digestText(field(part,"sha256")), "Invalid volume");
        bytes+=n;
    }
    require(bytes == number(m,"compressed_size",1ULL<<40), "Invalid compressed length");
    if (type=="virtual") {
        (void)rasterIdentities(m);
        require((id=="peru-raster" || id=="brazil-raster") && !count && !size && !bytes, "Unknown acquisition");
    } else {
        require((type=="vector" || type=="terrain" || type=="hydro" || type=="shapes") &&
                count && size && bytes, "Empty or unsupported pack");
    }
}
struct Hash {
    std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> ctx{EVP_MD_CTX_new(),EVP_MD_CTX_free};
    Hash() { require(ctx && EVP_DigestInit_ex(ctx.get(),EVP_sha256(),nullptr)==1,"SHA-256 init"); }
    void add(const void* data, size_t n) { require(EVP_DigestUpdate(ctx.get(),data,n)==1,"SHA-256 update"); }
    std::string finish() {
        unsigned char bytes[32];
        require(EVP_DigestFinal_ex(ctx.get(),bytes,nullptr)==1,"SHA-256 finish");
        std::ostringstream out;
        for (auto b : bytes) out << std::hex << std::setw(2) << std::setfill('0') << unsigned(b);
        return out.str();
    }
};
template<class F> void blocks(const fs::path& path, std::stop_token stop, F consume) {
    std::vector<char> buffer(256*1024);
    std::ifstream file(path,std::ios::binary);
    while (file) {
        check(stop);
        file.read(buffer.data(),buffer.size());
        if (auto n=file.gcount()) consume(buffer.data(),size_t(n));
    }
    require(file.eof() && !file.bad(),"Pack read failed");
}
sqlite::Connection openDb(const fs::path& path, int flags) {
    return sqlite::open(reinterpret_cast<const char*>(path.u8string().c_str()),flags);
}
void integrity(const fs::path& path) {
    if (path.extension()!=".sqlite" && path.extension()!=".sqlite3") return;
    char header[16];
    std::ifstream input(path,std::ios::binary);
    require(fs::file_size(path)>=512 && input.read(header,sizeof(header)) &&
            std::memcmp(header,"SQLite format 3",sizeof(header))==0,"Invalid SQLite header");
    input.close();
    auto db = openDb(path,SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA cache_size=-2048");
    const auto name=path.filename().string();
    if (name=="chart-inventory.sqlite" || name.starts_with("features.sqlite")) {
        Statement schema(db.get(),"PRAGMA user_version");
        require(schema.row() && schema.integer(0)==(name=="chart-inventory.sqlite"?5:11),"Wrong SQLite schema");
        if (name.starts_with("features.sqlite")) {
            Statement app(db.get(),"PRAGMA application_id");
            require(app.row() && app.integer(0)==0x42424e46,"Not a BBN feature store");
            Statement binding(db.get(),"SELECT path FROM generation_inventory_path");
            require(binding.row() && binding.textView(0)=="chart-inventory.sqlite" && !binding.row(),
                    "Nonportable feature database binding");
        }
        if (name=="features.sqlite") {
            Statement layout(db.get(),"SELECT count FROM feature_layout");
            require(layout.row() && layout.integer(0)==4 && !layout.row(),"Wrong feature layout");
        }
    }
    Statement test(db.get(),"PRAGMA quick_check");
    require(test.row() && test.textView(0)=="ok" && !test.row(),"Corrupt pack database");
}

// A volume boundary can bisect a frame, header, name or file. Keep at most
// one record open. The index stores the original headers for readback.
class Extract {
    fs::path root;
    std::ofstream index, file;
    std::string pending;
    size_t needed=8;
    enum class Phase { magic, header, path, body } phase=Phase::magic;
    U64 remaining{}, total, count;
    Hash hash;
    void complete() {
        file.close();
        phase=Phase::header;
        needed=12;
    }
public:
    Extract(fs::path to,const Json& m): root(std::move(to)), index(root/".bbn-index",std::ios::binary),
        total(m.at("installed_size").get<U64>()),count(m.at("file_count").get<U64>()) {
        index.exceptions(std::ios::failbit|std::ios::badbit);
        file.exceptions(std::ios::failbit|std::ios::badbit);
    }
    void accept(const char* data,size_t length) {
        hash.add(data,length);
        std::string_view input(data,length);
        while (!input.empty()) {
            if (phase==Phase::body) {
                auto n=std::min<U64>(remaining,input.size());
                file.write(input.data(),n);
                input.remove_prefix(n);
                if (!(remaining-=n)) complete();
                continue;
            }
            auto n=std::min(needed-pending.size(),input.size());
            pending.append(input.substr(0,n));
            input.remove_prefix(n);
            if (pending.size()!=needed) continue;
            if (phase==Phase::magic) {
                require(pending==std::string("BBNPAK1\0",8),"Invalid BBN signature");
                phase=Phase::header;
                needed=12;
            } else if (phase==Phase::header) {
                require(count>0,"Too many files");
                --count;
                static_assert(std::endian::native==std::endian::little);
                std::uint32_t bytes{};
                std::memcpy(&bytes,pending.data(),4);
                std::memcpy(&remaining,pending.data()+4,8);
                require(bytes && bytes<=1024 && remaining<=total,"Invalid record size");
                total-=remaining;
                needed=bytes;
                phase=Phase::path;
                index << pending;
            } else {
                safePath(pending);
                auto path=root/pending;
                fs::create_directories(path.parent_path());
                require(!fs::exists(path),"Duplicate entry");
                index << pending;
                file.open(path,std::ios::binary);
                phase=Phase::body;
                if (!remaining) complete();
            }
            pending.clear();
        }
    }
    void finish(const Json& m) {
        index.close();
        require(!total && !count && pending.empty() && phase==Phase::header &&
            m.at("content_sha256")==hash.finish(),"Incomplete or damaged pack");
    }
};
void verifyTree(const fs::path& root,const Json& m,std::stop_token stop,bool rehash) {
    const auto resolved=fs::canonical(root);
    Hash hash;
    hash.add("BBNPAK1\0",8);
    std::ifstream index(root/".bbn-index",std::ios::binary);
    index.exceptions(std::ios::badbit|std::ios::failbit);
    for (U64 i=0;i<m.at("file_count").get<U64>();++i) {
        check(stop);
        std::uint32_t len{};
        U64 size{};
        index.read(reinterpret_cast<char*>(&len),4);
        index.read(reinterpret_cast<char*>(&size),8);
        require(len && len<=1024,"Bad file index");
        std::string name(len,' ');
        index.read(name.data(),len);
        safePath(name);
        auto path=root/name;
        require(fs::canonical(path)==resolved/name && fs::file_size(path)==size,"Changed pack file "+name);
        integrity(path);
        if (rehash) {
            hash.add(&len,4);
            hash.add(&size,8);
            hash.add(name.data(),len);
            blocks(path,stop,[&](const char* p,size_t n){hash.add(p,n);});
        }
    }
    if (rehash) require(m.at("content_sha256")==hash.finish(),"Pack checksum changed");
    if (m.at("type")=="terrain") {
        auto folder=root/"normalized-terrain-v3";
        chart::TerrainPackIndex runs(folder/"runs.txt");
        auto db=openDb(folder/"pack.sqlite3",SQLITE_OPEN_READONLY);
        sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA cache_size=-512");
        Statement app(db.get(),"PRAGMA application_id"), schema(db.get(),"PRAGMA user_version");
        require(app.row() && app.integer(0)==0x42424e54 && schema.row() && schema.integer(0)==3,
                "Incompatible terrain database");
        require(number(m,"maximum_zoom",24)==U64(runs.maximumZoom()), "Terrain depth differs from manifest");
        Hash indexDigest;
        blocks(folder/"runs.txt",stop,[&](const char* data,size_t length){indexDigest.add(data,length);});
        require(indexDigest.finish()==field(m,"terrain_index_sha256"),"Wrong terrain coverage index");
        std::vector<U64> levels(runs.maximumZoom()+1);
        std::array<sqlite3_int64,3> previous{-1,-1,-1};
        Statement tiles(db.get(),"SELECT zoom,x,y,generation FROM terrain_tiles ORDER BY generation,zoom,x,y");
        U64 count=0;
        while (tiles.row()) {
            check(stop);
            auto z=tiles.integer(0), x=tiles.integer(1), y=tiles.integer(2);
            const std::array<sqlite3_int64,3> key{z,x,y};
            require(tiles.type(0)==SQLITE_INTEGER && tiles.type(1)==SQLITE_INTEGER &&
                    tiles.type(2)==SQLITE_INTEGER && previous<key, "Invalid or duplicate terrain key");
            previous=key;
            require(z>=0 && z<=24 && x>=0 && x<(1LL<<z) && y>=0 && y<(1LL<<z) &&
                    tiles.textView(3)=="bbn-pack-v1" && runs.contains(int(z),int(x),int(y)),
                    "Terrain tile outside its index");
            ++levels.at(static_cast<size_t>(z));
            ++count;
        }
        require(count==runs.size() && count==number(m,"terrain_tiles",1ULL<<40) &&
                m.at("tiles_per_zoom")==Json(levels), "Incomplete terrain index");
    }
    if (m.at("type")=="hydro") require(fs::is_regular_file(root/"hydro/hydro.sqlite"),"Missing hydro database");
    if (m.at("type")=="shapes")
        for (auto level:{"low","medium","high","full"})
            require(fs::is_regular_file(root/"basemap/prepared"/level/"mesh.sqlite"),"Missing basemap mesh");
    if (m.at("type")=="vector") {
        auto db=openDb(root/"chart-inventory.sqlite",SQLITE_OPEN_READONLY);
        sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF; PRAGMA cache_size=-512");
        Statement heads(db.get(),"SELECT h.identity,r.source,r.generation_manifest,r.fingerprint "
            "FROM head h JOIN revision r ON h.active=r.id WHERE h.collection='installed'");
        const auto meshOrder="/"+std::string(chart::preparedMeshDirectory)+"/"+
            chart::preparedOrderPrefix(field(m,"mesh_format"));
        U64 count=0;
        while (heads.row()) {
            check(stop);
            const auto source=heads.text(1), manifest=heads.text(2), fingerprint=heads.text(3);
            safePath(source);
            safePath(manifest);
            require(digestText(fingerprint) && manifest.starts_with("dataset-generations/"+fingerprint+meshOrder) &&
                    fs::is_regular_file(root/source) && fs::is_regular_file(root/manifest) &&
                    fs::is_regular_file((root/manifest).replace_extension(".mesh")),"Incomplete chart "+heads.text(0));
            ++count;
        }
        require(count && count==number(m,"chart_count",2000000),"Inventory count mismatch");
        for (auto name:{"features.sqlite","chart-inventory.sqlite","features.sqlite.part-0.sqlite",
                        "features.sqlite.part-1.sqlite","features.sqlite.part-2.sqlite","features.sqlite.part-3.sqlite"})
            require(fs::is_regular_file(root/name),"Missing vector database");
    }
}
void download(const std::string& url,const fs::path& dest,const Json& part,
              std::stop_token stop,std::ostream& out) {
    auto size=part.at("size").get<U64>();
    for (int attempt=0;;++attempt) {
        check(stop);
        chart::HttpFetchOptions options;
        options.timeoutSeconds=7200;
        options.identityEncoding=true;
        require(!fs::is_symlink(dest) && (!fs::exists(dest) ||
                (fs::is_regular_file(dest) && fs::hard_link_count(dest)==1)), "Unsafe partial download");
        Hash digest;
        options.onWrite=[&](const char* p,size_t n){ digest.add(p,n); };
        options.resumeFrom=fs::exists(dest)?fs::file_size(dest):0;
        chart::HttpFetchResult result;
        chart::DownloadProgress report=[&](U64 n,U64){out << n << "/" << size << " bytes\n" << std::flush;};
        options.progress=&report;
        try {
            // Hash a resumed prefix once. Fresh volumes need no extra read from microSD.
            if (options.resumeFrom && options.resumeFrom<=size) blocks(dest,stop,options.onWrite);
            if (options.resumeFrom<size) chart::fetchHttps(url,dest,size,stop,options,result);
            if (fs::file_size(dest)==size && digest.finish()==field(part,"sha256")) return;
            fs::remove(dest);
            throw std::runtime_error("Volume checksum mismatch");
        } catch (...) {
            if (result.rangeRefused) fs::remove(dest);
            if (attempt>=3 || stop.stop_requested()) throw;
            std::this_thread::sleep_for(500ms*(1<<attempt));
        }
    }
}
void unpack(const Json& m,const fs::path& stage,const fs::path& source,std::stop_token stop,std::ostream& out) {
    const auto id=field(m,"id");
    Extract sink(stage,m);
    std::unique_ptr<ZSTD_DCtx,decltype(&ZSTD_freeDCtx)> decoder(ZSTD_createDCtx(),ZSTD_freeDCtx);
    require(decoder && !ZSTD_isError(ZSTD_DCtx_setParameter(decoder.get(),ZSTD_d_windowLogMax,25)),
            "Cannot create bounded Zstd decoder");
    std::vector<char> buffer(256*1024);
    size_t more=1;
    for (const auto& part:m.at("volumes")) {
        auto name=field(part,"name");
        out << name << '\n' << std::flush;
        auto path=source/name;
        if (source.empty()) {
            path=stage.parent_path()/(field(part,"sha256")+".part");
            download(std::string(base)+id+"-v1-"+field(m,"revision")+"/"+name,path,part,stop,out);
        } else if (!fs::exists(path) && m.at("volumes").size()==1) path=source/(id+".bbnpak");
        require(!fs::is_symlink(path) && fs::file_size(path)==part.at("size").get<U64>(),"Wrong volume size");
        Hash hash;
        blocks(path,stop,[&](const char* data,size_t n) {
            hash.add(data,n);
            ZSTD_inBuffer input{data,n,0};
            while (input.pos<n) {
                check(stop);
                require(more!=0,"Trailing compressed bytes");
                ZSTD_outBuffer output{buffer.data(),buffer.size(),0};
                more=ZSTD_decompressStream(decoder.get(),&output,&input);
                require(!ZSTD_isError(more),"Corrupt Zstd frame");
                sink.accept(buffer.data(),output.pos);
            }
        });
        require(hash.finish()==field(part,"sha256"),"Incorrect volume hash");
    }
    require(!more,"Truncated compressed frame");
    sink.finish(m);
    verifyTree(stage,m,stop,false);
}
struct Box { double west=180,south=90,east=-180,north=-90; };
std::vector<Box> bounds(const Json& m) {
    std::vector<Box> result;
    for (const auto& polygon:m.at("coverage").at("coordinates")) {
        Box box;
        for (const auto& point:polygon.at(0)) {
            auto x=point.at(0).get<double>(), y=point.at(1).get<double>();
            require(std::abs(x)<=180 && std::abs(y)<=90,"Invalid geographic extent");
            box.west=std::min(box.west,x); box.east=std::max(box.east,x);
            box.south=std::min(box.south,y); box.north=std::max(box.north,y);
        }
        require(box.west<=box.east && box.south<=box.north,"Empty footprint");
        result.push_back(box);
    }
    return result;
}
struct Selection {
    Box extent;
    double radiusNm{};
};
Selection selection(std::string value,bool radius) {
    std::replace(value.begin(),value.end(),',',' ');
    std::istringstream in(value);
    Box b;
    double radiusNm{};
    require(bool(in>>b.west>>b.south>>b.east) && std::abs(b.west)<=180 && std::abs(b.south)<=90,
            "Expected longitude,latitude and radius or extent");
    if (radius) {
        require(b.east>0 && b.east<=11000,"Invalid radius in NM");
        radiusNm=b.east;
        double dy=b.east/59.6, latitude=std::min(90.,std::abs(b.south)+dy);
        double dx=std::min(180.,dy/std::cos(latitude*std::numbers::pi/180));
        b.east=b.west+dx; b.west-=dx;
        b.north=b.south+dy; b.south-=dy;
    } else {
        require(bool(in>>b.north) && std::abs(b.east)<=180 && b.north>=b.south && b.north<=90,"Invalid bounds");
        if (b.east<b.west) b.east+=360;
    }
    require((in>>std::ws).eof(),"Unexpected geographic selection argument");
    return {b,radiusNm};
}

struct Position { double lon,lat; };
bool crossesBox(Position a,Position b,const Box& box) {
    double lo=0,hi=1;
    auto clip=[&](double start,double end,double minValue,double maxValue) {
        if (start==end) return minValue<=start && start<=maxValue;
        double left=(minValue-start)/(end-start),right=(maxValue-start)/(end-start);
        if (left>right) std::swap(left,right);
        lo=std::max(lo,left);
        hi=std::min(hi,right);
        return lo<=hi;
    };
    return clip(a.lon,b.lon,box.west,box.east) && clip(a.lat,b.lat,box.south,box.north);
}

constexpr double radians=std::numbers::pi/180.;
constexpr double earthNm=6371008.8/1852.;
double distanceNm(Position a,Position b) {
    auto sq=[](double v){return v*v;};
    double h=sq(std::sin((a.lat-b.lat)*radians/2))+
        std::cos(a.lat*radians)*std::cos(b.lat*radians)*sq(std::sin((a.lon-b.lon)*radians/2));
    return 2*earthNm*std::asin(std::sqrt(std::clamp(h,0.,1.)));
}

// GeoJSON segments interpolate linearly in longitude and latitude. The
// equirectangular length bounds the spherical arc length from above, so
// a midpoint can rule out the entire subsegment without missing a crossing.
bool crossesRadius(Position a,Position b,Position centre,double radiusNm) {
    if (a.lat==b.lat) {
        const auto [west,east]=std::minmax(a.lon,b.lon);
        for (int shift:{-360,0,360})
            if (distanceNm(centre,{std::clamp(centre.lon+shift,west,east),a.lat})<=radiusNm+1./1852.)
                return true;
        return false;
    }
    Position mid{(a.lon+b.lon)/2,(a.lat+b.lat)/2};
    double distance=distanceNm(mid,centre);
    if (distance<=radiusNm) return true;
    double halfLength=earthNm*radians*std::hypot(a.lon-mid.lon,a.lat-mid.lat);
    if (distance>radiusNm+halfLength) return false;
    if (halfLength<=1./1852.) return true; // include boundary contacts within one metre
    return crossesRadius(a,mid,centre,radiusNm) || crossesRadius(mid,b,centre,radiusNm);
}

bool overlaps(const Selection& query,const Json& m) {
    const auto& area=query.extent;
    const Position centre{(area.west+area.east)/2,(area.south+area.north)/2};
    const auto envelopes=bounds(m);
    size_t index=0;
    for (const auto& polygon:m.at("coverage").at("coordinates")) {
        const auto& b=envelopes.at(index++);
        if (b.north<area.south || b.south>area.north) continue;
        for (int dx:{-360,0,360}) {
            if (b.west+dx>area.east || b.east+dx<area.west) continue;
            bool inside=false;
            for (const auto& ring:polygon) {
                auto point=[&](const Json& xy) {
                    return Position{xy.at(0).get<double>()+dx,xy.at(1).get<double>()};
                };
                auto a=point(ring.at(0));
                for (size_t i=1;i<ring.size();++i) {
                    auto next=point(ring.at(i));
                    if (crossesBox(a,next,area) &&
                        (!query.radiusNm || crossesRadius(a,next,centre,query.radiusNm))) return true;
                    if ((a.lat>centre.lat)!=(next.lat>centre.lat) &&
                        centre.lon<a.lon+(next.lon-a.lon)*(centre.lat-a.lat)/(next.lat-a.lat))
                        inside=!inside;
                    a=next;
                }
            }
            if (inside) return true;
        }
    }
    return false;
}
using Entries=std::map<std::string,Json>;
class Registry {
    sqlite::Connection db;
public:
    Registry():db(openDb(directory/"registry.sqlite",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE)) {
        sqlite3_busy_timeout(db.get(),3000);
        sqlite::execute(db.get(),R"(
            CREATE TABLE IF NOT EXISTS active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);
            CREATE TABLE IF NOT EXISTS history(id TEXT,revision TEXT,manifest TEXT,PRIMARY KEY(id,revision));
            CREATE TABLE IF NOT EXISTS footprints(n INTEGER PRIMARY KEY,id TEXT);
            CREATE VIRTUAL TABLE IF NOT EXISTS extent USING rtree(n,w,e,s,north);
        )");
    }
    Entries installed() {
        Entries entries;
        Statement rows(db.get(),"SELECT id, manifest FROM active");
        while(rows.row()) {
            auto m=Json::parse(rows.text(1));
            validate(m);
            require(field(m,"id")==rows.text(0),"Invalid registry entry");
            entries.emplace(rows.text(0),std::move(m));
        }
        return entries;
    }
    void change(const std::string& id,const Json* m) {
        sqlite::Transaction txn(db.get());
        for (auto sql:{"INSERT OR REPLACE INTO history SELECT * FROM active WHERE id=?",
                      "DELETE FROM active WHERE id=?",
                      "DELETE FROM extent WHERE n IN (SELECT n FROM footprints WHERE id=?)",
                      "DELETE FROM footprints WHERE id=?"}) {
            Statement s(db.get(),sql); s.bind(1,id); s.run();
        }
        if (m) {
            Statement add(db.get(),"INSERT INTO active VALUES(?,?,?)");
            add.bind(1,id); add.bind(2,field(*m,"revision")); add.bind(3,m->dump()); add.run();
            Statement ref(db.get(),"INSERT INTO footprints(id) VALUES(?)");
            Statement geo(db.get(),"INSERT INTO extent VALUES(?,?,?,?,?)");
            for (auto b:bounds(*m)) {
                ref.bind(1,id); ref.run();
                geo.bind(1,sqlite3_last_insert_rowid(db.get()));
                geo.bind(2,b.west); geo.bind(3,b.east); geo.bind(4,b.south); geo.bind(5,b.north);
                geo.run();
            }
        }
        txn.commit();
        chart::setPackRoot(directory);
    }
    void prune(std::string_view only={}) {
        Statement rows(db.get(),"SELECT id,revision FROM history EXCEPT SELECT id,revision FROM active");
        std::vector<std::pair<std::string,std::string>> stale;
        while(rows.row()) stale.emplace_back(rows.text(0),rows.text(1));
        for (auto& [id,rev]:stale) {
            if (!only.empty() && id!=only) continue;
            require(token(id) && token(rev) && !fs::is_symlink(directory/id),"Invalid retired pack");
            try {
                chart::CacheLock lock(directory/id/(rev+".lease"),{},LOCK_EX|LOCK_NB);
                fs::remove_all(directory/id/rev);
                Statement del(db.get(),"DELETE FROM history WHERE id=? AND revision=?");
                del.bind(1,id); del.bind(2,rev); del.run();
            } catch (const std::system_error& e) {
                if (e.code()!=std::errc::resource_unavailable_try_again) throw;
            }
        }
    }
};
// Fingerprint provider-owned panels locally. The public virtual manifest
// never contains redistributed charts or a device-specific installation hash.
std::string rasterDigest(const Json& m,const fs::path& path,std::stop_token stop) {
    const auto root=fs::canonical(path);
    require(!fs::is_symlink(path/"chart-inventory.sqlite"),"Unsafe raster inventory");
    Hash hash;
    auto add=[&](const fs::path& file) {
        const auto name=file.lexically_relative(path).generic_u8string();
        const U64 len=name.size(), size=fs::file_size(file);
        hash.add(&len,8);
        hash.add(name.data(),name.size());
        hash.add(&size,8);
        blocks(file,stop,[&](const char* p,size_t n){hash.add(p,n);});
    };
    integrity(path/"chart-inventory.sqlite");
    auto db=openDb(path/"chart-inventory.sqlite",SQLITE_OPEN_READONLY);
    sqlite::execute(db.get(),"PRAGMA trusted_schema=OFF");
    auto expected = rasterIdentities(m);
    Statement heads(db.get(),"SELECT r.generation_manifest,h.identity FROM head h JOIN revision r ON h.active=r.id "
                             "WHERE h.collection='installed' ORDER BY h.identity");
    while(heads.row()) {
        check(stop);
        const auto identity = heads.text(1);
        // The live Peru listings may add sheets beyond the indexed minimum.
        if (!expected.erase(identity))
            require(m.at("id")=="peru-raster" && identity.starts_with("peru:"),
                    "Unexpected raster identity " + identity);
        auto manifest=heads.text(0);
        safePath(manifest);
        const auto file=path/manifest;
        require(fs::is_regular_file(file) && fs::canonical(file)==root/manifest,"Missing or unsafe raster generation");
        hash.add(identity.data(),identity.size()+1);
        add(file);
        const auto source=file.parent_path()/"source";
        require(!fs::is_symlink(source),"Unsafe raster source");
        std::map<std::u8string,fs::path> members;
        bool panel=false;
        for (const auto& item:fs::recursive_directory_iterator(source)) {
            check(stop);
            require(!item.is_symlink(),"Unsafe raster member");
            if (item.is_directory()) continue;
            require(item.is_regular_file() && members.size()<4096,"Invalid raster members");
            auto ext=item.path().extension().u8string();
            for (auto& c:ext) if (c>=u8'A' && c<=u8'Z') c+=32;
            if (ext==u8".kap" && item.file_size()) panel=true;
            members.emplace(item.path().lexically_relative(source).generic_u8string(),item.path());
        }
        require(panel,"Missing raster panel "+identity);
        for (const auto& member:members) add(member.second);
    }
    if (!expected.empty()) throw std::runtime_error("Missing raster chart " + *expected.begin());
    return hash.finish();
}
void verify(const Json& m,const fs::path& path,std::stop_token stop) {
    if (m.at("type")=="virtual") {
        require(rasterDigest(m,path,stop)==field(m,"local_raster_sha256"),"Raster contents changed");
    } else verifyTree(path,m,stop,true);
}
void install(Registry& registry,Json m,const fs::path& source,bool offline,std::stop_token stop,std::ostream& out) {
    auto id=field(m,"id"), rev=field(m,"revision");
    auto parent=directory/id, dest=parent/rev, stage=parent/(".stage-"+rev);
    require(!fs::is_symlink(parent) && !fs::is_symlink(dest) && !fs::is_symlink(stage),"Unsafe destination");
    fs::create_directories(parent);
    const bool raster=m.at("type")=="virtual";
    auto recordRaster=[&](const fs::path& root) {
        m["local_raster_sha256"]=rasterDigest(m,root,stop);
        U64 size=0;
        for (const auto& item:fs::recursive_directory_iterator(root)) {
            check(stop);
            require(!item.is_symlink(),"Unsafe raster file");
            if (item.is_regular_file()) size+=item.file_size();
        }
        m["disk_usage"]=size;
    };
    if (fs::exists(dest)) {
        if (raster) recordRaster(dest);
        else verify(m,dest,stop);
    } else {
        if (!raster) fs::remove_all(stage);
        fs::create_directories(stage);
        if (raster) {
            require(!offline && acquireRaster && m.at("operation")==id,"Virtual packs need original provider access");
            acquireRaster(id,stage,out,stop);
            recordRaster(stage);
        } else unpack(m,stage,source,stop,out);
        check(stop);
        fs::rename(stage,dest);
    }
    registry.change(id,&m);
    if (source.empty()) for (auto& v:m.at("volumes")) fs::remove(parent/(field(v,"sha256")+".part"));
    out << "Activated " << id << ' ' << rev << '\n';
}
fs::path utf8Path(const std::string& name) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()),name.size()));
}
int execute(const std::vector<std::string>& args,std::ostream& out,std::stop_token stop) {
    bool acceptedNoaa=false;
    bool offline=false, json=false, dry=false, terrain=false, all=false, updates=false;
    std::string operation;
    std::set<std::string> ids,groups,regions;
    std::vector<Selection> areas;
    std::map<std::string,fs::path> sources;
    Entries entries;
    auto select=[&](std::string op) {
        require(operation.empty() || operation==op,"Conflicting pack commands");
        operation=op;
    };
    auto local=[&](fs::path path) {
        auto filename=path.filename().string();
        auto pos=filename.find(".bbnpak");
        if (pos!=filename.npos) path=path.parent_path()/(filename.substr(0,pos)+".manifest.json");
        auto m=read(path);
        validate(m);
        auto id=field(m,"id");
        require(entries.emplace(id,m).second,"Multiple revisions supplied for "+id);
        sources[id]=fs::absolute(path).parent_path();
        ids.insert(id);
    };
    for (size_t i=0;i<args.size();++i) {
        const auto& arg=args[i];
        auto next=[&](){require(++i<args.size(),"Missing argument for "+arg);return args[i];};
        if (arg=="--offline") offline=true;
        else if (arg=="--accept-noaa-enc") acceptedNoaa=true;
        else if (arg=="--json") json=true;
        else if (arg=="--dry-run") dry=true;
        else if (arg=="--with-3d") terrain=true;
        else if (arg=="--with-shapes") ids.insert("world-shapes");
        else if (arg=="--with-tides-currents") ids.insert("tides-currents");
        else if (arg=="--list-installed-packs" || arg=="--pack-status") select("installed");
        else if (arg=="--list-packs") select("list");
        else if (arg=="--list-pack-regions") select("regions");
        else if (arg=="--pack-info") {select("info");ids.insert(next());}
        else if (arg=="--check-pack-updates") select("check");
        else if (arg=="--prune-packs") select("prune");
        else if (arg=="--verify-packs") {select("verify");all=true;}
        else if (arg=="--verify-pack") {select("verify");ids.insert(next());}
        else if (arg=="--remove-pack") {select("remove");ids.insert(next());}
        else if (arg=="--update-packs") {select("download");updates=true;all=true;}
        else if (arg=="--update-pack") {select("download");updates=true;ids.insert(next());}
        else if (arg=="--install-pack") {select("local");local(utf8Path(next()));}
        else if (arg=="--install-pack-dir") {
            select("local");
            for (auto& file:fs::directory_iterator(utf8Path(next())))
                if (file.path().filename().u8string().ends_with(u8".manifest.json")) local(file.path());
        } else if (arg=="--download-pack") {select("download");ids.insert(next());}
        else if (arg=="--download-pack-region") {select("download");regions.insert(next());}
        else if (arg=="--download-packs-radius" || arg=="--download-packs-bbox") {
            select("download");areas.push_back(selection(next(),arg.ends_with("radius")));
        } else if (arg=="--download-packs-noaa-usa") {select("download");groups.insert("noaa");}
        else if (arg=="--download-packs-osea-europe" || arg=="--download-packs-osea-japan" ||
                 arg=="--download-packs-osea-australia") {
            select("download");groups.insert(arg.substr(arg.rfind('-')+1));
        } else throw std::invalid_argument("Unknown pack argument "+arg);
    }
    require((operation=="download" || !terrain) && (!terrain || !ids.empty() ||
            !groups.empty() || !regions.empty() || !areas.empty() || all),"Invalid --with-3d selection");
    require(!operation.empty() && !directory.empty(),"Missing pack operation or directory");
    fs::create_directories(directory);
    chart::CacheLock lock(directory/".pack-lock",stop);
    Registry registry;
    auto active=registry.installed();
    if (operation=="prune") {if (!dry) registry.prune(); return 0;}
    if (operation=="verify" || operation=="remove" || operation=="installed") entries=active;
    else if (operation!="local") {
        require(!offline,"Remote catalogue unavailable in offline mode");
        auto temp=directory/".catalog.tmp";
        chart::fetchHttps(std::string(base)+"catalog-v1/catalog.json",temp,8<<20,stop);
        auto catalog=read(temp);
        fs::remove(temp);
        require(number(catalog,"version",1)==1 && catalog.at("packs").is_array() &&
                catalog.at("packs").size()<=1024,"Unsupported published catalogue");
        for (auto& m:catalog.at("packs")) {
            validate(m);
            require(entries.emplace(field(m,"id"),m).second,"Duplicate catalog ID");
        }
        for (const auto& [id,entry]:entries) {
            if (entry.at("type")!="vector" || !entry.contains("terrain")) continue;
            auto child=entries.find(field(entry,"terrain"));
            if (child==entries.end()) continue; // A region may precede its optional terrain release.
            const auto& relief=child->second;
            require(relief.at("type")=="terrain" && field(relief,"charts")==id &&
                    relief.at("region")==entry.at("region") && relief.at("coverage")==entry.at("coverage") &&
                    relief.at("collection")==entry.at("collection"),"Mismatched regional relief");
        }
    }
    if (all) for (auto& [id,m]:active) ids.insert(id);
    if (operation=="list" || operation=="regions" || operation=="installed" || operation=="check" || operation=="info") {
        if (operation=="list") for (auto& [id,m]:active) if (!entries.contains(id)) {
            entries[id]=m;
            entries[id]["installed_only"]=true;
        }
        Json list=Json::array();
        for (auto [id,m]:entries) {
            auto old=active.contains(id)?field(active.at(id),"revision"):"";
            m["installed_revision"]=old;
            const bool expired = !old.empty() && expiredForecast(active.at(id));
            if (id=="tides-currents") {
                m["predictions_expired"]=expiredForecast(m);
                m["installed_predictions_expired"]=expired;
            }
            if (operation=="check" && (old.empty() || (!expired && old==field(m,"revision")))) continue;
            if (operation=="regions" && (m.at("type")!="vector" && m.at("type")!="virtual")) continue;
            if (operation=="info" && !ids.contains(id)) continue;
            if (!json) {
                if (operation=="info") out << m.dump(2) << '\n';
                else out << (operation=="regions"?field(m,"region"):id) << "  " << field(m,"name")
                    << "  " << field(m,"revision") << "  " << m.at("compressed_size") << " bytes  installed "
                    << (old.empty()?"-":old)
                    << (expired ? "  installed predictions expired" : "")
                    << (expiredForecast(m) && old!=field(m,"revision") ? "  offered predictions expired" : "") << '\n';
            }
            list.push_back(std::move(m));
        }
        require(operation!="info" || !list.empty(),"Unknown pack");
        if (json) out << Json{{"packs",list},{"available_space",fs::space(directory).available}}.dump();
        return 0;
    }
    for (auto& [id,m]:entries) {
        if (m.at("type")!="vector" && m.at("type")!="virtual") continue;
        if (groups.contains(field(m,"collection")) || regions.contains(field(m,"region")) ||
            std::ranges::any_of(areas,[&](const Selection& query){return overlaps(query,m);})) ids.insert(id);
    }
    if (terrain) for (const auto& id:std::set<std::string>(ids))
        if (entries.at(id).contains("terrain")) ids.insert(field(entries.at(id),"terrain"));
    require(all || !ids.empty(),"No matching packs");
    U64 installed=0,downloadBytes=0,temporary=0;
    std::vector<std::string> pending;
    for (const auto& id:ids) {
        require(entries.contains(id),"Missing pack "+id);
        const auto& m=entries.at(id);
        auto old=active.contains(id)?field(active.at(id),"revision"):"";
        require(!updates || !old.empty(),"Not installed: "+id);
        if (operation=="verify") {
            verify(m,directory/id/old,stop);
            out << "Verified " << id << '\n';
        } else if (operation=="remove") {
            if (!dry) {registry.change(id,nullptr);registry.prune(id);}
            out << "Remove " << id << '\n';
        } else {
            require(!expiredForecast(m),"Refusing expired predictions for "+id);
            out << id << " installed " << (old.empty()?"-":old) << " requested " << m.at("revision")
                << " dependencies " << m.at("dependencies") << '\n';
            if (old==field(m,"revision")) {
                require(active.at(id).at("content_sha256")==m.at("content_sha256"),"Revision content conflict");
                continue;
            }
            if (m.at("type")=="vector" && ensurePortrayal)
                require(m.value("portrayal_catalogue","")=="33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c",
                        "Unsupported IHO portrayal catalogue");
            validateNoaaAgreement(m);
            pending.push_back(id);
            // An interrupted activation can leave a complete revision on
            // disk. install() verifies it before changing the registry.
            const auto parent=directory/id;
            const auto revision=parent/field(m,"revision");
            require(!fs::is_symlink(parent) && !fs::is_symlink(revision),"Unsafe destination");
            if (fs::is_directory(revision)) continue;
            installed+=m.at("installed_size").get<U64>();
            if (m.at("type")=="virtual") {
                // USB manifests still fetch from the provider. Reserve space
                // for the snapshot and staging even with older null estimates.
                auto estimate=[&](const char* key,U64 fallback) {
                    return !m.contains(key) || m.at(key).is_null() ? fallback : number(m,key,1ULL<<40);
                };
                const bool brazil=id=="brazil-raster";
                const U64 transfer=estimate("download_bytes",brazil?247737112:0);
                const U64 storage=estimate("installed_bytes",0);
                const U64 budget=std::max<U64>(storage,brazil?560ULL<<20:336ULL<<20);
                downloadBytes+=transfer;
                installed+=budget;
                // On filesystems without hard links the staging copy may
                // coexist with installed panels until the import finishes.
                if (brazil) temporary=std::max(temporary,std::max<U64>(transfer,247737112)+budget);
                out << "Provider download " << (transfer?std::to_string(transfer):"unknown")
                    << ", install budget " << budget << " bytes (estimated)\n";
                continue;
            }
            if (operation=="download") {
                U64 bytes=0;
                for (auto& v:m.at("volumes")) {
                    auto file=directory/id/(field(v,"sha256")+".part");
                    auto n=v.at("size").get<U64>();
                    bytes+=n-(fs::exists(file)?std::min<U64>(n,fs::file_size(file)):0);
                }
                downloadBytes+=bytes;
                temporary=std::max(temporary,bytes);
            }
        }
    }
    if (pending.empty()) return 0;
    // Resolve selection first. Check the entire batch before downloading or
    // activating any member, including terrain with overlapping ENC sources.
    const bool noaa = std::ranges::any_of(pending,[&](const std::string& id) {
        return needsNoaaAgreement(entries.at(id));
    });
    if (noaa && !dry) {
        out << noaaAgreement <<
            "\nBBN prepares unofficial modified chart data. It does not satisfy official chart carriage requirements. "
            "Use current official charts. Do not extract or use the NOAA contents without accepting the terms above.\n" << std::flush;
        if (!acceptedNoaa) {
            out << "Review the NOAA ENC agreement and rerun with --accept-noaa-enc to agree.\n";
            return agreementRequired;
        }
    }
    auto space=fs::space(directory).available;
    out << "Bytes: download " << downloadBytes << ", install " << installed << ", temporary "
        << temporary << ", available " << space << '\n';
    if (!dry) {
        require(installed+temporary+(16<<20)<space,"Not enough space for pack installation");
        // Resolve symbols after consent, before writing any member of a
        // mixed install. A missing USB catalogue must not strand a whole pack.
        if (ensurePortrayal) {
            for (const auto& id:pending) {
                if (entries.at(id).at("type")!="vector") continue;
                out << "Checking IHO S-101 symbol catalogue and palette atlases\n" << std::flush;
                ensurePortrayal(sources[id],offline,stop);
                check(stop);
            }
        }
        for (auto& id:pending) install(registry,entries.at(id),sources[id],offline,stop,out);
    }
    return 0;
}
} // namespace

void configure(fs::path root,Acquire handler,EnsurePortrayal ensure) {
    ensurePortrayal=std::move(ensure);
    directory=std::move(root);
    acquireRaster=handler;
    chart::setPackRoot(directory);
}
int run(const std::vector<std::string>& args,std::ostream& out,const std::atomic_bool* cancel) {
    try {
        std::stop_source source;
        std::jthread watcher;
        if (cancel) watcher=std::jthread([&](std::stop_token stop) {
            while (!stop.stop_requested() && !cancel->load()) std::this_thread::sleep_for(100ms);
            if (cancel->load()) source.request_stop();
        });
        return execute(args,out,source.get_token());
    } catch (const std::exception& error) {
        out << "Pack operation failed: " << error.what() << '\n';
        return 1;
    }
}
} // namespace bbn::packs
