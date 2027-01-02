// Copyright (c) 2026 Mikhail Grushinskiy
#include "platform/long_path.hpp"
#include "packs/session.hpp"
#include "scheduler/scheduler.hpp"
#include "packs/integrity_vfs.hpp"
#include "packs/noaa_agreement.hpp"
#include "packs/unpack.hpp"
#include "charts/dataset_generation.hpp"
#include "charts/pack_roots.hpp"
#include "terrain/pack_index.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/http_fetch.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstring>
#include <numbers>
#include <fstream>
#include <future>
#include <iomanip>
#include <map>
#include <set>
#include <sstream>
#include <syncstream>
#include <thread>

namespace chart_api::chart {
// Only the reviewed products and revisions. Consent and storage are always rechecked.
struct PackCatalogue {
    bool media{};
    std::map<std::string,nlohmann::json> products;
    std::map<std::string,std::string> installed;
};
}

namespace chart_api::packs {
namespace chart = ::chart;
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using U64 = std::uint64_t;
using sqlite::Statement;
using namespace std::chrono_literals;

constexpr auto base = "https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/";
using chart::packVersion;
using chart::platform::extendedPath;
Session application;
namespace api = ::chart_api::chart;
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
// A pack that an earlier release installed stays registered until it is updated
// or removed. It is not drawn, and only its metadata is read.
bool outdated(const Json& m) { return m.at("version")!=packVersion; }
void validate(const Json& m) {
    const auto id = field(m,"id"), rev = field(m,"revision"), type = field(m,"type");
    require(!outdated(m), "Pack " + id + " has version " + m.at("version").dump() +
            ", but this release reads version " + std::to_string(packVersion));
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
        m.at("portable")==true && m.at("byte_order")=="little" &&
        m.at("feature_shards")==4 && m.at("depth_shades")==4 && m.at("compatibility")=="bbn-cache-5" &&
        !m.contains("architecture") && !m.contains("os") && !m.contains("platform") && !m.contains("gpu"), "Incompatible pack " + id);
    require(m.at("dependencies").is_array() && m.at("dependencies").empty(), "Unsupported dependencies");
    validateCoverage(m.at("coverage"));
    const auto generator=field(m,"generator");
    require(generator.size()==40 && generator.find_first_not_of("0123456789abcdef")==generator.npos &&
            !m.at("sources").empty() && !m.at("attribution").empty(),
            "Missing pack provenance");
    if (type=="vector") {
        require(m.at("routing_schema")==5 && m.at("depth_reference_schema")==5 &&
                m.at("feature_schema")==11 && m.at("inventory_schema")==5 &&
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
template<class F,class Buffer> void blocks(const fs::path& path,std::stop_token stop,F consume,Buffer acquire) {
    std::ifstream file(path,std::ios::binary);
    while (file) {
        check(stop);
        auto buffer=acquire();
        file.read(buffer.data(),static_cast<std::streamsize>(buffer.size()));
        if (auto n=file.gcount()) consume(buffer.data(),size_t(n));
    }
    require(file.eof() && !file.bad(),"Pack read failed");
}
template<class F> void blocks(const fs::path& path,std::stop_token stop,F consume) {
    // Verification can visit tens of thousands of small files. Only touch
    // the bytes read instead of zeroing a full block for each of them.
    constexpr size_t blockSize = 256 << 10;
    auto buffer = std::make_unique_for_overwrite<char[]>(blockSize);
    blocks(path,stop,consume,[&]{return std::span(buffer.get(),blockSize);});
}
sqlite::Connection openDb(const fs::path& path, int flags, const char* vfs=nullptr) {
    return sqlite::open(reinterpret_cast<const char*>(path.u8string().c_str()),flags,"Open SQLite database",vfs);
}
// quick_check can spend minutes inside one sqlite3_step on an SD card.
// Sample page reads on this private connection, without scanning a second time.
struct DatabaseCheck {
    sqlite3* db;
    std::stop_token stop;
    const std::function<void(U64)>& report;
    U64 pageSize{};
    std::exception_ptr failure{};
    static int tick(void* context) noexcept {
        auto& scan=*static_cast<DatabaseCheck*>(context);
        if (scan.stop.stop_requested()) return 1;
        int pages=0,unused=0;
        if (scan.pageSize && sqlite3_db_status(scan.db,SQLITE_DBSTATUS_CACHE_MISS,&pages,&unused,0)==SQLITE_OK &&
            pages>0) {
            try { scan.report(scan.pageSize*pages); }
            catch (...) { scan.failure=std::current_exception(); return 1; }
        }
        return 0;
    }
    ~DatabaseCheck() { sqlite3_progress_handler(db,0,nullptr,nullptr); }
};
void integrity(const fs::path& path,std::stop_token stop,const std::function<void(U64)>& progress={}) {
    if (!packDatabase(path)) return;
    char header[16];
    std::ifstream input(path,std::ios::binary);
    require(fs::file_size(path)>=512 && input.read(header,sizeof(header)) &&
            std::memcmp(header,"SQLite format 3",sizeof(header))==0,"Invalid SQLite header");
    input.close();
    auto db = openDb(path,SQLITE_OPEN_READONLY,integrityVfs());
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
    DatabaseCheck scan{db.get(),stop,progress};
    if (progress) {
        Statement page(db.get(),"PRAGMA page_size");
        if (page.row()) scan.pageSize=static_cast<U64>(page.integer(0));
    }
    sqlite3_progress_handler(db.get(),4096,DatabaseCheck::tick,&scan);
    // The handler runs once per 4096 pages, which a card can take half a
    // second or more to read. An interrupt ends the scan at the next page.
    const std::stop_callback interrupt(stop,[&db]{sqlite3_interrupt(db.get());});
    try {
        Statement test(db.get(),"PRAGMA quick_check");
        require(test.row() && test.textView(0)=="ok" && !test.row(),"Corrupt pack database");
    } catch (...) {
        check(stop);
        if (scan.failure) std::rethrow_exception(scan.failure);
        throw;
    }
}

using VerificationProgress = std::function<void(double)>;
// Without rehash, the caller has just extracted the files. The digest of the
// stream and every database were checked on the way to the card.
void verifyTree(const fs::path& root,const Json& m,std::stop_token stop,bool rehash,
                const VerificationProgress& verified={}) {
    // Measure the existing verification passes, including the final chart
    // inventory or terrain index. No additional directory walk or file read.
    const auto files=m.at("file_count").get<U64>();
    const auto bytes=m.at("installed_size").get<U64>();
    const U64 records=m.at("type")=="vector" ? number(m,"chart_count",2000000) :
                      m.at("type")=="terrain" ? number(m,"terrain_tiles",1ULL<<40) : 0;
    const auto passes=1+int(rehash)+int(records!=0);
    U64 inspected=0,hashed=0;
    auto update=[&](U64 items=0) {
        if (!verified) return;
        const double checked=double(inspected)/(bytes+files);
        verified((checked+(rehash?double(hashed)/bytes:0)+(records?double(items)/records:0))/passes);
    };
    const auto resolved=extendedPath(fs::canonical(root));
    Hash hash;
    hash.add("BBNPAK5\0",8);
    std::ifstream index(root/".bbn-index",std::ios::binary);
    index.exceptions(std::ios::badbit|std::ios::failbit);
    for (U64 i=0;i<files;++i) {
        check(stop);
        std::uint32_t len{};
        U64 size{};
        index.read(reinterpret_cast<char*>(&len),4);
        index.read(reinterpret_cast<char*>(&size),8);
        require(len && len<=1024,"Bad file index");
        std::string name(len,' ');
        index.read(name.data(),len);
        safePath(name);
        const auto path=extendedPath(resolved/name);
#ifdef _WIN32
        // canonical() can fail on extended paths. Reject every reparse
        // point, including junctions in the middle of a member name.
        auto parent=path.parent_path();
        while (parent!=resolved) {
            chart::platform::FileInfo info{};
            require(parent.has_relative_path() && chart::platform::lstat(parent,&info)==0 &&
                    S_ISDIR(info.st_mode),"Unsafe pack directory "+name);
            parent=parent.parent_path();
        }
        chart::platform::FileInfo info{};
        require(chart::platform::lstat(path,&info)==0 && S_ISREG(info.st_mode) && U64(info.st_size)==size,
                "Changed pack file "+name);
#else
        require(fs::canonical(path)==path && fs::file_size(path)==size,"Changed pack file "+name);
#endif
        const auto before=inspected;
        if (!rehash) {
            // Checked in the page cache, see unpack().
        } else if (verified && size>=(8ULL<<20)) {
            integrity(path,stop,[&](U64 read) {
                // quick_check walks the B-trees and checks table rows.
                // Budget two passes so a large table doesn't look complete
                // halfway through. Credit any remainder when SQLite returns.
                inspected=before+std::min(size,read/2);
                update();
            });
        } else integrity(path,stop);
        inspected=before+size+1;
        update();
        if (rehash) {
            hash.add(&len,4);
            hash.add(&size,8);
            hash.add(name.data(),len);
            blocks(path,stop,[&](const char* p,size_t n){
                hash.add(p,n);
                hashed+=n;
                update();
            });
        }
    }
    if (rehash) require(m.at("content_sha256")==hash.finish(),"Pack checksum changed");
    if (m.at("type")=="terrain") {
        auto folder=root/"normalized-terrain-v5";
        require(!fs::exists(folder/"depths.sqlite") && !m.contains("chart_depths"),"Terrain must use chart depth references");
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
                    tiles.textView(3)=="bbn-pack-v5" && runs.contains(int(z),int(x),int(y)),
                    "Terrain tile outside its index");
            ++levels.at(static_cast<size_t>(z));
            ++count;
            if (count%256==0) update(count);
        }
        require(count==runs.size() && count==records &&
                m.at("tiles_per_zoom")==Json(levels), "Incomplete terrain index");
        update(count);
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
                    fs::is_regular_file(extendedPath(root/source)) && fs::is_regular_file(extendedPath(root/manifest)) &&
                    fs::is_regular_file(extendedPath(root/manifest).replace_extension(".mesh")),"Incomplete chart "+heads.text(0));
            update(++count);
        }
        require(count && count==records,"Inventory count mismatch");
        for (auto name:{"routing.sqlite","depths.sqlite"}) {
            // Route planning no longer reads the first one.
            if (std::string_view(name)=="routing.sqlite" && !fs::exists(root/name)) continue;
            auto index=openDb(root/name,SQLITE_OPEN_READONLY);
            Statement version(index.get(),"PRAGMA user_version");
            require(version.row() && version.integer(0)==5,"Incompatible chart index");
        }
        for (auto name:{"features.sqlite","chart-inventory.sqlite","features.sqlite.part-0.sqlite",
                        "features.sqlite.part-1.sqlite","features.sqlite.part-2.sqlite","features.sqlite.part-3.sqlite"})
            require(fs::is_regular_file(root/name),"Missing vector database");
    }
}
using Stage = api::PackInstallStage;
struct Progress {
    const api::PackRequest* request{};
    api::PackInstallProgress event{};
    using Clock = std::chrono::steady_clock;
    Clock::time_point last{};
    U64 previous{};
    double validated{};
    // Databases are checked as they are extracted, so the shares advance together.
    void extracted(U64 bytes) {
        event.bytesExtracted=bytes;
        if (event.bytesToExtract) validated=double(bytes)/event.bytesToExtract;
    }
    void send(Stage stage, std::string message = {}, bool force=false) {
        if (!request || !request->onProgress || request->preview) return;
        auto now = Clock::now();
        if (!force && stage == event.stage && now-last < 200ms) return;
        auto& e=event;
        e.remaining.reset();
        const auto rate=e.bytesPerSecond;
        e.bytesPerSecond=0;
        if (stage==Stage::downloading && stage==e.stage && now-last>=100ms && e.bytesDownloaded>previous) {
            e.bytesPerSecond=(e.bytesDownloaded-previous)/std::chrono::duration<double>(now-last).count();
            if (rate>0) e.bytesPerSecond=0.7*rate+0.3*e.bytesPerSecond;
            if (e.bytesToDownload>=e.bytesDownloaded)
                e.remaining=std::chrono::seconds(static_cast<long long>((e.bytesToDownload-e.bytesDownloaded)/e.bytesPerSecond));
        }
        last=now;
        previous=e.bytesDownloaded;
        e.stage=stage;
        e.message=std::move(message);
        if(stage==Stage::installed) e.overallFraction=1;
        else if(auto total=e.workBytes())
            e.overallFraction=std::min(.99,(e.bytesDownloaded+e.bytesExtracted+validated*e.validationBytes())/total);
        request->onProgress(e);
    }
    VerificationProgress verification() {
        if (!request || !request->onProgress) return {};
        send(Stage::validating);
        return [this](double fraction) {
            validated=std::max(validated,std::min(1.,fraction));
            if (!event.workBytes()) event.overallFraction=std::min(.99,validated);
            send(Stage::validating);
        };
    }
};
// Keep the digest in the transport write path. A completed .part is reusable
// after an interrupted installation, but must pass the same SHA-256 check.
void download(const std::string& url, const fs::path& dest, const Json& part,
              std::stop_token stop, const std::function<void(U64,int)>& report,
              const std::function<void(Stage)>& activity, const std::function<void()>& discard) {
    bool reconnect=false;
    const auto size=part.at("size").get<U64>();
    for (int attempt=0;;++attempt) {
        check(stop);
        chart::HttpFetchOptions options;
        options.timeoutSeconds=7200;
        // Leave a stalled connection behind on the next range request.
        options.closeStalled=reconnect;
        options.receiveBufferBytes=256L << 10;
        options.identityEncoding=true;
        options.checkPayloadSpace=true;
        require(!fs::is_symlink(dest) && (!fs::exists(dest) ||
                (fs::is_regular_file(dest) && fs::hard_link_count(dest)==1)), "Unsafe partial download");
        Hash digest;
        VolumeCache cache(dest,VolumeCache::download,stop);
        U64 position=0;
        auto next=Progress::Clock::now();
        options.onWrite=[&](const char* p,size_t n){
            digest.add(p,n);
            cache.advance(n);
            position+=n;
            if (position>options.resumeFrom && Progress::Clock::now()>=next) {
                report(position,0);
                next=Progress::Clock::now()+200ms;
            }
        };
        options.resumeFrom=fs::exists(dest)?fs::file_size(dest):0;
        chart::HttpFetchResult result;
        try {
            if (options.resumeFrom && options.resumeFrom<=size) {
                activity(Stage::checkingSaved);
                blocks(dest,stop,options.onWrite);
            }
            if (options.resumeFrom<size) {
                report(position,1);
                try { chart::fetchHttps(url,dest,size,stop,options,result); }
                catch (...) {
                    report(position,-1);
                    throw;
                }
                report(position,-1);
            }
            if (position==size && fs::file_size(dest)==size && digest.finish()==field(part,"sha256")) {
                return;
            }
            discard();
            throw chart::RetryableDownloadError("Volume checksum mismatch");
        } catch (const std::exception& error) {
            if (result.rangeRefused) discard();
            else if (!dynamic_cast<const chart::RetryableDownloadError*>(&error)) throw;
            if (attempt>=3 || stop.stop_requested()) throw;
            if (dynamic_cast<const chart::StalledDownload*>(&error)) reconnect=true;
            activity(Stage::retrying);
            std::mutex mutex;
            std::unique_lock lock(mutex);
            std::condition_variable_any{}.wait_for(lock,stop,500ms*(1<<attempt),[]{return false;});
        }
    }
}

// The v5 catalogue has no inter-pack dependencies. The single installation
// lane takes a pack whose distinct volumes are all verified. If there is none,
// it extracts a pack from the volumes that are still growing.
// Never post an entire catalogue or all the parts of one large pack.
constexpr unsigned maxTransfers=4;
int installOrder(std::string_view id) {
    return id=="world-shapes" ? 0 : id=="world-3d" ? 1 : 2;
}
struct Transfer {
    Progress meter;
    fs::path parent;
    std::string url;
    struct Volume {
        const Json* manifest;
        U64 prefix;
    };
    std::vector<Volume> parts;
    std::size_t posted{}, running{}, verified{};
    std::exception_ptr error;
    bool extracting{};
    bool discarded{}; // A volume started over. An early reader may have seen damaged bytes.
    U64 left() const { return meter.event.bytesToDownload-meter.event.bytesDownloaded; }
    bool basemap() const { return installOrder(meter.event.packId)<2; }
    bool ready() const { return !running && (error || posted==parts.size()); }
};

class Transfers {
    std::stop_source stop;
    chart::Scheduler network;
    const unsigned limit;
    std::mutex mutex, progressMutex;
    std::condition_variable_any changed;
    std::vector<Transfer*> active;
    Transfer* installing{};
    unsigned running{};
    std::exception_ptr fatal;
    std::vector<std::jthread> workers;
    std::ostream& log;

    void fetch(Transfer& pack, Transfer::Volume volume) {
        const auto& part=*volume.manifest;
        const auto token=stop.get_token();
        check(token);
        fs::create_directories(pack.parent);
        const auto path=pack.parent/(field(part,"sha256")+".part");
        auto& meter=pack.meter;
        U64 prior=volume.prefix;
        const auto name=field(part,"name");
        std::osyncstream(log) << name << '\n' << std::flush;
        download(pack.url+name,path,part,token,[&](U64 bytes,int change) {
            {
                // Aggregate multipart positions, excluding bytes already on disk.
                // A range refusal or damaged prefix grows the remaining plan.
                std::lock_guard lock(progressMutex);
                auto& event=meter.event;
                const auto credited=prior-volume.prefix;
                if (bytes<volume.prefix) {
                    event.bytesToDownload+=volume.prefix-bytes;
                    volume.prefix=bytes;
                }
                event.bytesDownloaded=event.bytesDownloaded-credited+(bytes-volume.prefix);
                prior=bytes;
                if (change>0) ++event.activeTransfers;
                if (change<0) --event.activeTransfers;
                meter.send(event.activeTransfers?Stage::downloading:Stage::verifyingDownload,{},change!=0);
            }
            if (change<=0)
                std::osyncstream(log) << name << " " << bytes << "/" << part.at("size") << " bytes\n" << std::flush;
        },[&](Stage stage) {
            std::lock_guard lock(progressMutex);
            if (!meter.event.activeTransfers) meter.send(stage);
        },[&] {
            {
                std::lock_guard lock(progressMutex);
                pack.discarded=true;
            }
            fs::remove(path);
        });
        std::lock_guard lock(progressMutex);
        if (++pack.verified==pack.parts.size()) {
            meter.send(Stage::verifyingDownload);
            meter.send(pack.extracting?Stage::extracting:Stage::waitingForInstall);
        }
    }
    // Called with mutex held, including when a worker frees a network slot
    // while the owner is validating or syncing another revision.
    void fill() {
        while (running<limit && !stop.stop_requested() && !fatal) {
            Transfer* next=nullptr;
            // The pack being extracted comes first among equals.
            auto candidates=active;
            if (installing) candidates.insert(candidates.begin(),installing);
            for (auto p:candidates) {
                if (p->error || p->posted==p->parts.size()) continue;
                // Give the required map its parts first. Spare slots still
                // fetch other packs while the map is in flight.
                if (p->basemap()) { next=p; break; }
                if (!next || p->running<next->running) next=p;
            }
            if (!next) break;
            auto part=next->parts[next->posted++];
            ++next->running;
            ++running;
            network.post(chart::Priority::nearbyChart,[this,next,part] {
                std::exception_ptr error;
                try { fetch(*next,part); }
                catch (...) { error=std::current_exception(); }
                std::lock_guard lock(mutex);
                --next->running;
                --running;
                if (error && !next->error) next->error=error;
                try { fill(); }
                catch (...) { fatal=std::current_exception(); }
                changed.notify_one();
            });
        }
    }
public:
    Transfers(unsigned capacity,std::ostream& output):network(capacity),limit(capacity),log(output) {
        for (unsigned i=0;i<limit;++i)
            workers.emplace_back([this](std::stop_token token) {
                chart::platform::lowerThreadPriority();
                network.work(token);
            });
    }
    ~Transfers() {
        stop.request_stop();
        network.close();
        workers.clear();
    }
    void cancel() { stop.request_stop(); }

    bool complete(const Transfer& pack) {
        std::lock_guard lock(mutex);
        return pack.ready();
    }
    U64 left(const Transfer& pack) {
        std::lock_guard lock(progressMutex);
        return pack.left();
    }
    // Pauses a reader that has caught up with a growing volume.
    void idle(const Transfer& pack) {
        std::unique_lock lock(mutex);
        changed.wait_for(lock,stop.get_token(),50ms,[&]{return fatal || pack.error || pack.ready();});
        check(stop.get_token());
        if (fatal) std::rethrow_exception(fatal);
        if (pack.error) std::rethrow_exception(pack.error);
    }
    // Returns when no worker uses the pack any longer and its volumes are
    // verified. Throws the reason otherwise.
    void settle(const Transfer& pack) {
        std::unique_lock lock(mutex);
        changed.wait(lock,stop.get_token(),[&]{return fatal || pack.ready();});
        if (stop.stop_requested()) changed.wait(lock,[&]{return !pack.running;});
        check(stop.get_token());
        if (fatal) std::rethrow_exception(fatal);
        if (pack.error) std::rethrow_exception(pack.error);
    }
    // Active transfers report the stage and the new total themselves.
    void extracted(Transfer& pack,U64 bytes) {
        std::lock_guard lock(progressMutex);
        auto& meter=pack.meter;
        meter.extracted(bytes);
        if (pack.verified==pack.parts.size()) meter.send(Stage::extracting);
        else if (!meter.event.activeTransfers) meter.send(meter.event.stage);
    }

    // At most four packs in addition to the one being installed. Completed
    // archives occupy slots until the installer releases them. The returned
    // pack may still be in transfer.
    Transfer& take(std::span<Transfer>& pending,const fs::path& root,U64 installBytes) {
        // Failed transfers keep reusable files, and another process may use
        // space between admissions. Count only outstanding writes here.
        api::PackReport budget;
        budget.installationBytes=installBytes;
        {
            std::lock_guard lock(progressMutex);
            for (const auto job:active) {
                const auto& e=job->meter.event;
                budget.temporaryBytes+=e.bytesToDownload-e.bytesDownloaded;
            }
        }
        budget.availableBytes=fs::space(root).available;
        std::unique_lock lock(mutex);
        installing=nullptr;
        while (!pending.empty() && active.size()<limit+1) {
            budget.temporaryBytes+=pending.front().meter.event.bytesToDownload;
            if (!budget.fitsStorage()) {
                if (!active.empty()) break; // Let an installation release space.
                auto& blocked=pending.front();
                pending=pending.subspan(1);
                blocked.error=std::make_exception_ptr(std::runtime_error("Not enough space for pack installation"));
                return blocked;
            }
            active.push_back(&pending.front());
            pending=pending.subspan(1);
        }
        check(stop.get_token());
        if (fatal) std::rethrow_exception(fatal);
        // The map stays in front even if a small region has finished first.
        std::lock_guard progress(progressMutex);
        auto next=active.begin();
        if (!active.front()->basemap() || active.front()->ready()) {
            next=std::ranges::find_if(active,&Transfer::ready);
            // Otherwise the one with the least left to transfer, so that the
            // card works from the first bytes on.
            if (next==active.end()) next=std::ranges::min_element(active,{},&Transfer::left);
        }
        auto& pack=**next;
        pack.extracting=true;
        active.erase(next);
        installing=&pack;
        fill();
        return pack;
    }
};
// The kernel cannot interrupt a flush, which takes minutes for a large pack on
// a slow card. The thread owns all it uses, so that a cancelled installation
// can leave it behind. The files deleted meanwhile are no longer written.
std::future<void> flush(const std::shared_ptr<chart::platform::FilesystemSync>& storage) {
    std::packaged_task<void()> work([storage]{storage->sync();});
    auto saved=work.get_future();
    std::thread(std::move(work)).detach();
    return saved;
}
// A flush that is about to finish still keeps the complete revision for the
// next run. A longer one must not hold up the cancellation.
void finish(std::future<void> saving,std::stop_token stop) {
    constexpr auto grace=1s;
    while (saving.wait_for(50ms)!=std::future_status::ready)
        if (stop.stop_requested() && saving.wait_for(grace)!=std::future_status::ready) check(stop);
    saving.get();
}
// Reads a volume while it is being downloaded. The file only grows, and its
// new bytes are still in the page cache. They are not verified yet.
void follow(const fs::path& path,U64 size,Unpacker& files,Transfers& lane,const Transfer& job) {
    for (U64 position=0;position<size;) {
        const bool growing=!lane.complete(job);
        // A restarted volume is another file under the same name.
        const auto file=chart::platform::open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
        for (std::ptrdiff_t n=1;file>=0 && n>0 && position<size;) {
            const auto buffer=files.input();
            n=chart::platform::pread(file,buffer.data(),std::min<U64>(buffer.size(),size-position),
                                     static_cast<chart::platform::Offset>(position));
            if (n<=0) break;
            position+=static_cast<U64>(n);
            try { files.submit(static_cast<size_t>(n)); }
            catch (...) { chart::platform::close(file); throw; }
        }
        if (file>=0) chart::platform::close(file);
        files.check();
        if (position<size) {
            require(growing,"Cannot read downloaded volume");
            lane.idle(job);
        }
    }
}
// With a transfer lane, the volumes may still be downloading.
std::future<void> unpack(const Json& m,const fs::path& stage,const fs::path& source,std::stop_token stop,
                         std::ostream& out,Transfer& job,Transfers* lane,
                         const std::shared_ptr<chart::platform::FilesystemSync>& storage) {
    auto& meter=job.meter;
    const auto id=field(m,"id");
    const auto bytes=m.at("installed_size").get<U64>(), count=m.at("file_count").get<U64>();
    auto volume=[&](const Json& part) {
        auto name=field(part,"name");
        if (source.empty()) return stage.parent_path()/(field(part,"sha256")+".part");
        auto path=source/name;
        if (!fs::exists(path) && m.at("volumes").size()==1) path=source/(id+".bbnpak");
        return path;
    };
    const auto inspect=[](const fs::path& file,std::stop_token halt) { integrity(file,halt); };
    std::optional<Unpacker> files;
    const auto finishWrites=[&] {
        require(files->finishWrites()==field(m,"content_sha256"),"Incomplete or damaged pack");
    };
    if (lane) {
        out << "Unpacking " << id << " during the download\n" << std::flush;
        try {
            files.emplace(stage,bytes,count,stop,[&](U64 written) { lane->extracted(job,written); },inspect);
            for (const auto& part:m.at("volumes"))
                follow(volume(part),part.at("size").get<U64>(),*files,*lane,job);
            finishWrites();
            lane->settle(job);
        } catch (...) {
            files.reset();
            lane->settle(job);
            if (!job.discarded) throw;
            // The verified volumes are on disk now. Start over from them.
            fs::remove_all(extendedPath(stage));
            fs::create_directories(stage);
            meter.extracted(0);
        }
    }
    if (!files) {
        meter.send(Stage::extracting);
        // The writer owns the meter until join. Compressed input may be
        // exhausted long before the last decoded blocks reach the card.
        files.emplace(stage,bytes,count,stop,[&](U64 written) {
            meter.extracted(written);
            meter.send(Stage::extracting);
        },inspect);
        for (const auto& part:m.at("volumes")) {
            out << field(part,"name") << '\n' << std::flush;
            const auto path=volume(part);
            require(!fs::is_symlink(path) && fs::file_size(path)==part.at("size").get<U64>(),"Wrong volume size");
            // Local media still needs a volume hash. Downloads passed that
            // check in the network lane. Both verify the decoded stream.
            std::optional<Hash> hash;
            if (!source.empty()) hash.emplace();
            VolumeCache cache(path,VolumeCache::source,stop);
            blocks(path,stop,[&](const char* data,size_t n) {
                if (hash) hash->add(data,n);
                cache.advance(n);
                files->submit(n);
            },[&]{return files->input();});
            require(!hash || hash->finish()==field(part,"sha256"),"Incorrect volume hash");
        }
        finishWrites();
    }
    // All writers are closed and both digests matched. Overlap the final
    // flush with the remaining SQLite scans as well as the layout check.
    check(stop);
    std::future<void> saving;
    if (bytes >= (8ULL<<20)) saving=flush(storage);
    out << "Checking " << id << '\n' << std::flush;
    meter.extracted(bytes);
    meter.send(Stage::validating);
    files->finishInspections();
    return saving;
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
Selection makeSelection(Box b,bool radius) {
    require(std::abs(b.west)<=180 && std::abs(b.south)<=90,"Invalid geographic selection");
    double radiusNm{};
    if (radius) {
        require(b.east>0 && b.east<=11000,"Invalid radius in NM");
        radiusNm=b.east;
        double dy=b.east/59.6, latitude=std::min(90.,std::abs(b.south)+dy);
        double dx=std::min(180.,dy/std::cos(latitude*std::numbers::pi/180));
        b.east=b.west+dx; b.west-=dx;
        b.north=b.south+dy; b.south-=dy;
    } else {
        require(std::abs(b.east)<=180 && b.north>=b.south && b.north<=90,"Invalid bounds");
        if (b.east<b.west) b.east+=360;
    }
    return {b,radiusNm};
}
Selection selection(std::string value,bool radius) {
    std::replace(value.begin(),value.end(),',',' ');
    std::istringstream in(value);
    Box b;
    require(bool(in>>b.west>>b.south>>b.east) && (radius || bool(in>>b.north)),
            "Expected longitude,latitude and radius or extent");
    require((in>>std::ws).eof(),"Unexpected geographic selection argument");
    return makeSelection(b,radius);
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
    const Session& session;
    const fs::path& directory;
    explicit Registry(const Session& context):db(openDb(context.directory/"registry.sqlite",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE)),session(context),directory(context.directory) {
        sqlite3_busy_timeout(db.get(),3000);
        if (Statement tables(db.get(),"SELECT count(*) FROM sqlite_master WHERE name IN "
                             "('active','history','footprints','extent')"); tables.row() && tables.integer(0)==4) return;
        // A chart session can read the file from now on. Never show it half of the tables.
        sqlite::Transaction creation(db.get());
        sqlite::execute(db.get(),R"(
            CREATE TABLE IF NOT EXISTS active(id TEXT PRIMARY KEY,revision TEXT,manifest TEXT);
            CREATE TABLE IF NOT EXISTS history(id TEXT,revision TEXT,manifest TEXT,PRIMARY KEY(id,revision));
            CREATE TABLE IF NOT EXISTS footprints(n INTEGER PRIMARY KEY,id TEXT);
            CREATE VIRTUAL TABLE IF NOT EXISTS extent USING rtree(n,w,e,s,north);
        )");
        creation.commit();
    }
    Entries installed() {
        Entries entries;
        Statement rows(db.get(),"SELECT id, manifest FROM active");
        while(rows.row()) {
            auto m=Json::parse(rows.text(1));
            if (!outdated(m)) validate(m);
            require(field(m,"id")==rows.text(0) && token(rows.text(0)) && token(field(m,"revision")),
                    "Invalid registry entry");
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
        if(session.activate) chart::setPackRoot(directory);
    }
    // Revisions that were replaced or removed and are still on the disk.
    U64 retiredBytes() {
        Statement rows(db.get(),"SELECT id,revision,manifest FROM history h WHERE NOT EXISTS "
                       "(SELECT 1 FROM active a WHERE a.id=h.id AND a.revision=h.revision)");
        U64 bytes=0;
        while(rows.row()) {
            const auto id=rows.text(0), rev=rows.text(1);
            std::error_code missing;
            if (!token(id) || !token(rev) || !fs::is_directory(directory/id/rev,missing)) continue;
            const auto m=Json::parse(rows.text(2));
            bytes+=m.value("disk_usage",m.value("installed_size",U64{}));
        }
        return bytes;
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
                fs::remove_all(extendedPath(directory/id/rev));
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
    integrity(path/"chart-inventory.sqlite",stop);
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
void verify(const Json& m,const fs::path& path,std::stop_token stop,const VerificationProgress& verified={}) {
    if (m.at("type")=="virtual") {
        require(rasterDigest(m,path,stop)==field(m,"local_raster_sha256"),"Raster contents changed");
    } else verifyTree(path,m,stop,true,verified);
}
// A crash between the durable registry commit and cleanup can leave
// authenticated volumes behind. Repeat cleanup on a current-pack retry.
void discardVolumes(const fs::path& parent,const Json& m) {
    if (fs::is_symlink(parent)) return;
    for (const auto& v:m.at("volumes")) {
        std::error_code ec;
        auto path=parent/(field(v,"sha256")+".part");
        if (fs::is_regular_file(fs::symlink_status(path,ec))) fs::remove(path,ec);
    }
}
void install(Registry& registry,Json m,const fs::path& source,bool offline,std::stop_token stop,std::ostream& out,
             Transfer& job,Transfers* lane) {
    auto& meter=job.meter;
    auto id=field(m,"id"), rev=field(m,"revision");
    auto acquireRaster = registry.session.acquireRaster;
    auto parent=registry.directory/id, dest=parent/rev, stage=parent/(".stage-"+rev);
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
        meter.send(Stage::validating);
        if (raster) recordRaster(dest);
        else verify(m,dest,stop,meter.verification());
    } else {
        const auto storage=std::make_shared<chart::platform::FilesystemSync>(parent);
        if (!raster) fs::remove_all(extendedPath(stage));
        fs::create_directories(stage);
        try {
            std::future<void> saving;
            if (raster) {
                require(!offline && acquireRaster && m.at("operation")==id,"Virtual packs need original provider access");
                acquireRaster(id,stage,out,stop);
                recordRaster(stage);
            } else {
                saving=unpack(m,stage,source,stop,out,job,lane,storage);
                check(stop);
                verifyTree(stage,m,stop,false,meter.verification());
            }
            check(stop);
            meter.send(Stage::saving);
            out << "Saving " << id << '\n' << std::flush;
            finish(saving.valid()?std::move(saving):flush(storage),stop);
            fs::rename(stage,dest);
        } catch (...) {
            // Provider imports can resume from their own cache. A partial
            // decompression cannot, so keep only the authenticated volumes.
            std::error_code ignored;
            if (!raster) fs::remove_all(extendedPath(stage),ignored);
            throw;
        }
    }
    // Also after a run that stopped behind the rename.
    chart::platform::syncDirectory(parent);
    // A pause while saving keeps the complete revision for the next run.
    check(stop);
    meter.send(Stage::registering);
    registry.change(id,&m);
    if (source.empty()) discardVolumes(parent,m);
    out << "Activated " << id << ' ' << rev << '\n';
}
fs::path utf8Path(const std::string& name) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(name.data()),name.size()));
}
std::string join(const std::vector<std::string>& names) {
    std::string text;
    for (const auto& name:names) text+=(text.empty()?"":", ")+name;
    return text;
}
std::string unknownPack(const std::string& id,const Entries& entries) {
    std::vector<std::string> similar;
    for (const auto& [name,m]:entries)
        if (m.at("type")!="terrain" && name.find(id)!=name.npos) similar.push_back(name);
    return "Unknown pack "+id+". "+(similar.empty() || similar.size()>8 ? "--list-packs shows the names." :
                                    "Did you mean "+join(similar)+"?");
}
void describeViewing(const fs::path& directory,const std::vector<std::string>& done,const Entries& entries,const Console& console,
                     std::ostream& out) {
    if (console.viewer.empty() || done.empty()) return;
    const auto command="\n  "+console.viewer;
    std::string view;
    bool relief=false;
    for (const auto& id:done) {
        const auto type=field(entries.at(id),"type");
        relief|=type=="terrain";
        if (!view.empty() || (type!="vector" && type!="virtual")) continue;
        if (const auto home=chart::packHome(directory/id/field(entries.at(id),"revision"))) {
            std::ostringstream text;
            text << std::setprecision(8) << " --view=" << home->west << ',' << home->south << ','
                 << home->east << ',' << home->north;
            view=text.str();
        }
    }
    out << "\nInstalled " << join(done) << ".\nOpen the charts with" << command << view << '\n';
    if (relief) out << "For 3D relief, tilt the chart above 60 degrees or start with" << command << view
                    << " --relief-mode exploration\n";
    if (std::ranges::find(done,"tides-currents")!=done.end())
        out << "Press Ctrl+T for tide stations and Ctrl+C for current stations.\n";
}
struct StorageEstimate {
    U64 transfer{}, storage{}, temporary{};
};
StorageEstimate providerEstimate(const Json& m) {
    const bool brazil=m.at("id")=="brazil-raster";
    auto estimate=[&](const char* key,U64 fallback) {
        return !m.contains(key) || m.at(key).is_null() ? fallback : number(m,key,1ULL<<40);
    };
    const auto transfer=estimate("download_bytes",brazil?247737112:0);
    const auto storage=std::max<U64>(estimate("installed_bytes",0),brazil?560ULL<<20:336ULL<<20);
    // With no hard links, Brazil's staging copy can coexist with installed panels.
    return {transfer,storage,brazil?std::max<U64>(transfer,247737112)+storage:0};
}

U64 remaining(const Json& m,const fs::path& parent,Transfer* plan=nullptr) {
    U64 bytes=0;
    std::map<std::string,U64> seen;
    for (const auto& v:m.at("volumes")) {
        const auto hash=field(v,"sha256");
        const auto n=v.at("size").get<U64>();
        // A digest names exactly one file. Download it once and read it at
        // every occurrence in manifest order during extraction.
        const auto [it,first]=seen.emplace(hash,n);
        require(it->second==n,"Inconsistent sizes for the same volume");
        if (!first) continue;
        const auto file=parent/(hash+".part");
        require(!fs::is_symlink(file),"Unsafe partial download");
        const auto prefix=fs::is_regular_file(file)?fs::file_size(file):0;
        bytes+=prefix<=n?n-prefix:n;
        if (plan) plan->parts.push_back({&v,prefix<=n?prefix:0});
    }
    return bytes;
}

api::PackInfo product(const Json& m,const std::string& old) {
    api::PackInfo p;
    p.id=field(m,"id");
    p.name=m.value("name",p.id);
    p.type=m.value("type","");
    p.region=m.value("region","");
    p.collection=m.value("collection","");
    p.revision=field(m,"revision");
    p.terrain=m.value("terrain","");
    p.installedRevision=old;
    p.compressedBytes=m.value("compressed_size",U64{});
    p.installedBytes=m.value("disk_usage",m.value("installed_size",U64{}));
    p.provider=m.value("provider","");
    if (!outdated(m) && p.type=="virtual") {
        const auto estimate=providerEstimate(m);
        p.compressedBytes=estimate.transfer;
        p.installedBytes=m.value("disk_usage",estimate.storage);
    }
    return p;
}

int execute(const std::vector<std::string>& input,std::ostream& out,std::stop_token stop,const Console& console,
            const Session& session, const api::PackRequest* request=nullptr, api::PackReport* report=nullptr,
            const std::function<void(double)>& progress={}, bool offline=false) {
    const auto& directory=session.directory;
    const auto& ensurePortrayal=session.ensurePortrayal;
    // --option=value works as in the viewer.
    std::vector<std::string> args;
    for (const auto& arg:input) {
        const auto split=arg.starts_with("--") ? arg.find('=') : arg.npos;
        args.push_back(arg.substr(0,split));
        if (split!=arg.npos) args.push_back(arg.substr(split+1));
    }
    bool acceptedNoaa=false;
    bool json=false, dry=false, terrain=false, all=false, updates=false;
    std::string operation;
    std::set<std::string> ids,groups,regions;
    std::vector<Selection> areas;
    std::map<std::string,fs::path> sources;
    std::set<fs::path> mediaRoots;
    Entries entries;
    auto select=[&](std::string op) {
        require(operation.empty() || operation==op,"Conflicting pack commands");
        operation=op;
    };
    auto local=[&](fs::path path,const std::string& expected={}) {
        auto filename=path.filename().string();
        auto pos=filename.find(".bbnpak");
        if (pos!=filename.npos) path=path.parent_path()/(filename.substr(0,pos)+".manifest.json");
        auto m=read(path);
        validate(m);
        auto id=field(m,"id");
        require(expected.empty() || expected==id,"Incorrect companion pack for "+expected);
        require(entries.emplace(id,m).second,"Multiple revisions supplied for "+id);
        sources[id]=fs::absolute(path).parent_path();
        mediaRoots.insert(sources.at(id));
        ids.insert(id);
    };
    auto localDirectory=[&](const fs::path& path) {
        mediaRoots.insert(fs::absolute(path));
        for (auto& file:fs::directory_iterator(path)) {
            check(stop);
            if (file.path().filename().u8string().ends_with(u8".manifest.json")) local(file.path());
        }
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
            localDirectory(utf8Path(next()));
        } else if (arg=="--download-pack") {select("download");ids.insert(next());}
        else if (arg=="--download-pack-region") {select("download");regions.insert(next());}
        else if (arg=="--download-packs-radius" || arg=="--download-packs-bbox") {
            select("download");areas.push_back(selection(next(),arg.ends_with("radius")));
        } else if (arg=="--download-packs-noaa-usa") {select("download");groups.insert("noaa");}
        else if (arg=="--download-packs-osea-europe" || arg=="--download-packs-osea-japan" ||
                 arg=="--download-packs-osea-australia") {
            select("download");groups.insert(arg.substr(arg.rfind('-')+1));
        } else throw std::invalid_argument("Unknown pack argument "+arg+
            ". Pack commands do not open the viewer, so leave out other options");
    }
    if (request) {
        const auto& r=*request;
        using A = api::PackAction;
        switch (r.action) {
        case A::available: select("list"); break;
        case A::installed: select("installed"); break;
        case A::regions: select("regions"); break;
        case A::info: select(offline?"installed":"info"); break;
        case A::check: select("check"); break;
        case A::install: select("download"); break;
        case A::update: select("download"); updates=true; break;
        case A::installMedia: select("local"); break;
        case A::verify: select("verify"); break;
        case A::remove: select("remove"); break;
        case A::prune: select("prune"); break;
        default: throw std::invalid_argument("Unknown pack action");
        }
        dry=r.preview;
        acceptedNoaa=r.acceptNoaaAgreement;
        const bool media=r.action==A::installMedia;
        terrain=!media && r.matchingTerrain;
        all=r.allInstalled;
        require(!all || r.action==A::verify || r.action==A::update, "Invalid all-installed selection");
        require(r.action!=A::info || r.ids.size()==1,"Expected one pack ID");
        require(r.action==A::install || (r.collections.empty() && r.bounds.empty() && r.radii.empty() &&
                r.regions.empty() && !r.tidesCurrents && (media || (!r.shapes && !terrain))), "Unexpected pack selection");
        require(r.action==A::installMedia ? (!r.media.empty() && r.ids.empty()) : r.media.empty(), "Invalid media selection");
        ids.insert(r.ids.begin(),r.ids.end());
        if (!media && r.shapes) ids.insert("world-shapes");
        if (r.tidesCurrents) ids.insert("tides-currents");
        regions.insert(r.regions.begin(),r.regions.end());
        constexpr std::array names{"noaa","europe","japan","australia"};
        for (auto group:r.collections) groups.insert(names.at(unsigned(group)));
        for (auto b:r.bounds) areas.push_back(makeSelection({b.west,b.south,b.east,b.north},false));
        for (auto c:r.radii) areas.push_back(makeSelection({c.center.longitude,c.center.latitude,c.nauticalMiles,0},true));
        for (const auto& path:r.media) {
            if (fs::is_directory(path)) {
                localDirectory(path);
                continue;
            }
            local(path);
            if (r.media.size()!=1) continue;
            // Resolve siblings once on the storage worker. A matching filename
            // alone cannot identify a chart on removable media.
            auto companion=[&](const std::string& id) {
                if (entries.contains(id)) return;
                const auto sibling=path.parent_path()/(id+".manifest.json");
                if (fs::exists(sibling)) local(sibling,id);
            };
            if (r.shapes) companion("world-shapes");
            if (r.matchingTerrain) {
                for (const auto& id:std::set<std::string>(ids)) {
                    const auto& m=entries.at(id);
                    if (!m.contains("terrain")) continue;
                    const auto relief=field(m,"terrain");
                    // validate() already restricts vector links to their paired ID.
                    require(m.at("type")=="vector" || (id=="world-shapes" && relief=="world-3d"),
                            "Invalid relief link");
                    companion(relief);
                }
            }
        }
        if (media && r.catalogue)
            require(r.catalogue->media && r.catalogue->products==entries,"Chart files changed after review");
    }
    // The --with options alone complete the packs that are already installed.
    const bool extras=operation.empty() && (terrain || !ids.empty());
    if (extras) operation="download";
    require(operation=="download" || !terrain,"Invalid --with-3d selection");
    require(!operation.empty() && !directory.empty(),"Missing pack operation or directory");
    fs::create_directories(directory);
    chart::CacheLock lock(directory/".pack-lock",stop);
    Registry registry(session);
    if (report) report->availableBytes=fs::space(directory).available;
    auto active=registry.installed();
    if (operation=="prune") {if (!dry) registry.prune(); return 0;}
    const bool installedOnly=operation=="verify" || operation=="remove" || operation=="installed";
    if (installedOnly) entries=active;
    else if (operation!="local") {
        require(!offline,"Remote catalogue unavailable in offline mode");
        if (request && request->action==api::PackAction::install && request->catalogue) {
            require(!request->catalogue->media,"Expected a published catalogue");
            entries=request->catalogue->products;
            report->catalogue=request->catalogue;
        } else {
            auto temp=directory/".catalog.tmp";
            chart::fetchHttps(std::string(base)+"catalog-v5/catalog.json",temp,8<<20,stop);
            auto catalog=read(temp);
            fs::remove(temp);
            require(catalog.at("version")==packVersion && catalog.at("packs").is_array() &&
                    catalog.at("packs").size()<=1024,"Unsupported published catalogue");
            for (auto& m:catalog.at("packs")) {
                validate(m);
                require(entries.emplace(field(m,"id"),m).second,"Duplicate catalog ID");
            }
        }
    }
    if (!installedOnly) {
        for (const auto& [id,entry]:entries) {
            if (entry.at("type")!="vector" || !entry.contains("terrain")) continue;
            auto child=entries.find(field(entry,"terrain"));
            if (child==entries.end()) continue; // A region may precede its optional terrain release.
            const auto& relief=child->second;
            require(relief.at("type")=="terrain" && field(relief,"charts")==id &&
                    relief.at("region")==entry.at("region") && relief.at("coverage")==entry.at("coverage") &&
                    relief.at("collection")==entry.at("collection"),"Mismatched regional relief");
        }
        if (report && !report->catalogue && (operation=="list" ||
            (dry && !updates && (operation=="download" || operation=="local")))) {
            auto snapshot=std::make_shared<api::PackCatalogue>();
            snapshot->media=operation=="local";
            snapshot->products=entries;
            for (const auto& [id,m]:active) snapshot->installed.emplace(id,field(m,"revision"));
            report->catalogue=std::move(snapshot);
        }
    }
    if (all) for (auto& [id,m]:active) ids.insert(id);
    if (operation=="list" || operation=="regions" || operation=="installed" || operation=="check" || operation=="info") {
        if (operation=="list") for (auto& [id,m]:active) if (!entries.contains(id)) {
            entries[id]=m;
            entries[id]["installed_only"]=true;
        }
        Json list=Json::array();
        std::size_t offers=0;
        for (auto [id,m]:entries) {
            auto old=active.contains(id)?field(active.at(id),"revision"):"";
            m["installed_revision"]=old;
            const bool expired = !old.empty() && expiredForecast(active.at(id));
            const bool unusable = !old.empty() && outdated(active.at(id));
            if (unusable) m["outdated"]=true;
            if (id=="tides-currents") {
                m["predictions_expired"]=expiredForecast(m);
                m["installed_predictions_expired"]=expired;
            }
            if (operation=="check") {
                if (old.empty() || (!expired && old==field(m,"revision"))) continue;
                offers+=!expiredForecast(m) && old!=field(m,"revision");
            }
            if (operation=="regions" && (m.at("type")!="vector" && m.at("type")!="virtual")) continue;
            if (request && request->action==api::PackAction::info && !ids.contains(id)) continue;
            if (operation=="info" && !ids.contains(id)) continue;
            if (report) {
                auto& p=report->packs.emplace_back(product(m,old));
                p.outdated=unusable;
                p.generatedUtc=m.value("generated_utc","");
                p.installedExpired=expired;
                p.offerExpired=expiredForecast(m);
                p.expired=p.installedExpired || p.offerExpired;
                if(m.contains("coverage")) for(const auto& polygon:m.at("coverage").at("coordinates")) {
                    auto& rings=p.coverage.emplace_back();
                    for(const auto& source:polygon){
                        auto& ring=rings.emplace_back();
                        for(const auto& xy:source)ring.push_back({xy.at(0).get<double>(),xy.at(1).get<double>()});
                    }
                }
                p.installedOnly=m.value("installed_only",false);
                if (!outdated(m)) {
                    const auto parent=directory/id;
                    if (old==p.revision) p.remainingBytes=0;
                    else if (!fs::is_symlink(parent)) {
                        if (fs::is_directory(parent/p.revision)) {
                            p.remainingBytes=0;
                            p.installedBytes=0; // A complete revision awaiting verification.
                        } else if (p.type!="virtual") p.remainingBytes=remaining(m,parent);
                        else if (p.compressedBytes) p.remainingBytes=p.compressedBytes;
                    }
                    p.requiresNoaaAgreement=needsNoaaAgreement(m);
                    for (auto b:bounds(m)) p.bounds.push_back({b.west,b.south,b.east,b.north});
                }
                continue;
            }
            if (!json) {
                if (operation=="info") out << m.dump(2) << '\n';
                else out << (operation=="regions"?field(m,"region"):id) << "  " << field(m,"name")
                    << "  " << field(m,"revision") << "  " << m.at("compressed_size") << " bytes  installed "
                    << (old.empty()?"-":old)
                    << (unusable ? "  outdated, needs an update" : "")
                    << (expired ? "  installed predictions expired" : "")
                    << (expiredForecast(m) && old!=field(m,"revision") ? "  offered predictions expired" : "") << '\n';
            }
            list.push_back(std::move(m));
        }
        if (report) {
            require(request->action!=api::PackAction::info || !report->packs.empty(),"Unknown pack");
            return 0;
        }
        require(operation!="info" || !list.empty(),"Unknown pack");
        if (operation=="check" && !json) {
            for (const auto& [id,m]:active)
                if (!entries.contains(id)) out << id << "  is no longer published. The installed revision stays in use\n";
            if (active.empty()) out << "No packs are installed\n";
            else if (!offers) out << "No updates for the installed packs\n";
            else if (!console.viewer.empty())
                out << "\nInstall " << (offers==1?"the update":"these updates") << " with\n  " << console.viewer
                    << " --update-packs\n";
        }
        if (json) out << Json{{"packs",list},{"available_space",fs::space(directory).available}}.dump();
        return 0;
    }
    for (const auto& region:regions)
        require(std::ranges::any_of(entries,[&](const auto& entry) {
            const auto type=field(entry.second,"type");
            return (type=="vector" || type=="virtual") && field(entry.second,"region")==region;
        }),"Unknown region "+region+". --list-pack-regions shows the names.");
    // What the publisher has withdrawn, or offers with expired predictions
    // only, must not hold back the updates of all other packs.
    if (updates && all) std::erase_if(ids,[&](const std::string& id) {
        const auto offer=entries.find(id);
        const bool withdrawn=offer==entries.end();
        if (!withdrawn && !expiredForecast(offer->second)) return false;
        out << "Skipped " << id << (withdrawn?", it is no longer published":", the offered predictions expired") << '\n';
        return true;
    });
    for (const auto& id:ids) if (!entries.contains(id))
        throw std::runtime_error(operation=="verify" || operation=="remove" ? "Not installed: "+id :
                                 updates && active.contains(id) ?
                                 id+" is no longer published. The installed revision stays in use" :
                                 unknownPack(id,entries));
    for (auto& [id,m]:entries) {
        if (m.at("type")!="vector" && m.at("type")!="virtual") continue;
        if (groups.contains(field(m,"collection")) || regions.contains(field(m,"region")) ||
            std::ranges::any_of(areas,[&](const Selection& query){return overlaps(query,m);})) ids.insert(id);
    }
    const auto addTerrain=[&](const std::string& id) {
        if (!entries.contains(id) || !entries.at(id).contains("terrain")) return;
        const auto relief=field(entries.at(id),"terrain");
        if (entries.contains(relief)) ids.insert(relief);
        else out << "3D relief for " << id << " is not published yet\n";
    };
    if (terrain) for (const auto& id:std::set<std::string>(ids)) addTerrain(id);
    if (terrain && extras) for (const auto& [id,m]:active) addTerrain(id);
    require(!extras || !ids.empty(),
            "No installed pack has 3D relief. Choose one, for example --download-pack osea-japan --with-3d");
    require(all || !ids.empty(),"No matching packs");
    if(request && request->onProgress) for(auto& id:ids) {
        Progress meter{request};
        meter.event.packId=id;
        meter.send(Stage::checkingStorage);
    }
    U64 installed=0,downloadBytes=0,temporary=0;
    const auto capacity=std::clamp(session.transferLimit,1u,maxTransfers);
    std::vector<U64> archives;
    std::vector<std::string> pending;
    std::map<std::string,Transfer> plans;
    std::mutex callbacks;
    api::PackRequest serialized;
    if (request && request->onProgress && !dry)
        serialized.onProgress=[&](const auto& event) {
            std::lock_guard lock(callbacks);
            request->onProgress(event);
        };
    for (const auto& id:ids) {
        require(entries.contains(id),"Missing pack "+id);
        const auto& m=entries.at(id);
        auto old=active.contains(id)?field(active.at(id),"revision"):"";
        require(!updates || !old.empty(),"Not installed: "+id);
        if (operation=="verify") {
            if (outdated(m)) {
                require(all,"Outdated pack "+id+", update it first");
                out << "Skipped outdated " << id << ", update it first\n";
                continue;
            }
            Progress meter{request};
            meter.event.packId=id;
            verify(m,directory/id/old,stop,meter.verification());
            meter.event.overallFraction=1.;
            meter.send(Stage::validating,{},true);
            if (report) report->verified.push_back(id);
            out << "Verified " << id << '\n';
        } else if (operation=="remove") {
            if (!dry) {registry.change(id,nullptr);registry.prune(id); if(report) report->removed.push_back(id);}
            out << "Remove " << id << '\n';
        } else {
            require(!expiredForecast(m),"Refusing expired predictions for "+id);
            out << id << " installed " << (old.empty()?"-":old) << " requested " << m.at("revision")
                << " dependencies " << m.at("dependencies") << '\n';
            api::PackInfo* preview=nullptr;
            if (report && dry) {
                preview=&report->packs.emplace_back(product(m,old));
                preview->remainingBytes=0;
                preview->requiresNoaaAgreement=needsNoaaAgreement(m);
            }
            if (old==field(m,"revision")) {
                require(active.at(id).at("content_sha256")==m.at("content_sha256"),"Revision content conflict");
                if (!dry && operation=="download") discardVolumes(directory/id,m);
                Progress meter{request};
                meter.event.packId=id;
                meter.send(Stage::installed);
                continue;
            }
            // The registry lock spans this check and activation. Another
            // installer may have changed the root since the wizard reviewed
            // it. Convergence to the requested revision above is safe.
            if (request && request->catalogue && (operation=="local" || request->action==api::PackAction::install)) {
                const auto& seen=request->catalogue->installed;
                require(seen.contains(id)?seen.at(id)==old:old.empty(),
                        "Installed revision changed for "+id+". Reload the catalogue.");
            }
            if (m.at("type")=="vector" && ensurePortrayal)
                require(m.value("portrayal_catalogue","")=="33cd0ac8bb883eb4484ab8c7e538f6701247e28ce02abd45326d50412bbbce6c",
                        "Unsupported IHO portrayal catalogue");
            validateNoaaAgreement(m);
            pending.push_back(id);
            auto& plan=plans[id];
            plan.meter.request=&serialized;
            plan.meter.event.packId=id;
            plan.parent=directory/id;
            plan.url=std::string(base)+id+"-v5-"+field(m,"revision")+"/";
            // An interrupted activation can leave a complete revision on
            // disk. install() verifies it before changing the registry.
            const auto parent=directory/id;
            const auto revision=parent/field(m,"revision");
            require(!fs::is_symlink(parent) && !fs::is_symlink(revision),"Unsafe destination");
            if (fs::is_directory(revision)) {
                plan.meter.event.savedRevisionBytes=m.at("installed_size").get<U64>();
                if (preview) preview->installedBytes=0;
                continue;
            }
            auto& event=plan.meter.event;
            event.bytesToExtract=m.at("installed_size").get<U64>();
            if (m.at("type")=="virtual") {
                const auto estimate=providerEstimate(m);
                event.bytesToDownload=estimate.transfer;
                downloadBytes+=estimate.transfer;
                installed+=estimate.storage;
                temporary=std::max(temporary,estimate.temporary);
                out << "Provider download " << (estimate.transfer?std::to_string(estimate.transfer):"unknown")
                    << ", install budget " << estimate.storage << " bytes (estimated)\n";
            } else {
                installed+=event.bytesToExtract;
                if (operation=="download") {
                    event.bytesToDownload=remaining(m,parent,&plan);
                    downloadBytes+=event.bytesToDownload;
                    archives.push_back(event.bytesToDownload);
                }
            }
            if (preview) preview->remainingBytes=event.bytesToDownload;
        }
    }
    // One revision being installed plus up to four active or ready archives.
    // Existing versions and partial files are already excluded from free space.
    std::ranges::sort(archives,std::greater<>{});
    U64 peak=0;
    for (size_t i=0;i<std::min<size_t>(archives.size(),capacity+1);++i) peak+=archives[i];
    temporary=std::max(temporary,peak);
    if (report) {
        report->downloadBytes=downloadBytes;
        report->temporaryBytes=temporary;
        report->installationBytes=installed;
    }
    const auto prepareSymbols=[&] {
        if (!ensurePortrayal || dry) return;
        // A pack can be current in a shared directory while this viewer's
        // writable cache has lost its symbols. Repair on a repeat install,
        // without blocking unrelated pending terrain or tide installations.
        const auto isVector=[&](const auto& id) { return entries.at(id).at("type")=="vector"; };
        const auto vectorPack=std::ranges::find_if(ids,isVector);
        const bool needed=pending.empty() ? operation!="verify" && vectorPack!=ids.end()
                                          : std::ranges::any_of(pending,isVector);
        if (!needed && !(request && request->ensurePortrayal)) return;
        // One shared catalogue serves the whole batch, even when the USB
        // bundle is on a different volume from the vector manifests.
        fs::path media;
        if (vectorPack!=ids.end() && sources.contains(*vectorPack)) media=sources.at(*vectorPack);
        for (const auto& root:mediaRoots) {
            check(stop);
            if (fs::is_regular_file(root/portrayalBundleName)) {
                media=root;
                break;
            }
        }
        out << "Checking IHO S-101 symbol catalogue and palette atlases\n" << std::flush;
        if (!pending.empty()) plans.at(pending.front()).meter.send(Stage::preparingSymbols);
        ensurePortrayal(media,offline || operation=="verify",stop);
        check(stop);
    };
    if (pending.empty()) {
        if (operation=="download" || operation=="local" || operation=="verify") prepareSymbols();
        if (operation=="download" || operation=="local") out << "Everything is installed and current\n";
        return 0;
    }
    // Resolve selection first. Check the entire batch before downloading or
    // activating any member, including terrain with overlapping ENC sources.
    std::vector<std::string> noaa;
    std::ranges::copy_if(pending,std::back_inserter(noaa),[&](const std::string& id) {
        return needsNoaaAgreement(entries.at(id));
    });
    if (report) report->requiresNoaaAgreement=!noaa.empty();
    if (!noaa.empty() && !dry) {
        out << noaaAgreement <<
            "\nBBN prepares unofficial modified chart data. It does not satisfy official chart carriage requirements. "
            "Use current official charts. Do not extract or use the NOAA contents without accepting the terms above.\n" << std::flush;
        out << "\nThese packs contain NOAA charts: " << join(noaa) << '\n' << std::flush;
        if (!acceptedNoaa && !(console.agree && console.agree())) {
            out << "Nothing was installed. If you agree to the terms above, run the same command again with "
                   "--accept-noaa-enc\n";
            return agreementRequired;
        }
    } else if (!noaa.empty()) {
        out << "Installing asks for the NOAA ENC agreement, or needs --accept-noaa-enc, for " << join(noaa) << '\n';
    }
    auto space=fs::space(directory).available;
    out << "Bytes: download " << downloadBytes << ", install " << installed << ", temporary "
        << temporary << ", available " << space << '\n';
    if (!dry) {
        std::ranges::stable_sort(pending,{},installOrder);
        api::PackReport budget;
        budget.availableBytes=space;
        budget.installationBytes=installed;
        budget.temporaryBytes=temporary;
        require(budget.fitsStorage(),"Not enough space for pack installation");
        // Resolve symbols after consent, before writing any member of a
        // mixed install. A missing USB catalogue must not strand a whole pack.
        prepareSymbols();
        std::vector<std::string> done,failed;
        std::vector<Transfer> jobs;
        jobs.reserve(pending.size());
        for (const auto& id:pending) {
            auto& plan=plans.at(id);
            plan.meter.send(Stage::queued);
            jobs.push_back(std::move(plan));
        }
        // Provider imports own their HTTP session and perform extraction as
        // part of acquisition. Run these alone after the prepared archives.
        // A complete revision awaiting activation has no network parts.
        // Keep such a basemap at the front even in a mixed download batch.
        const auto local=operation=="download" ?
            std::stable_partition(jobs.begin(),jobs.end(),[](const Transfer& t){return t.basemap() || !t.parts.empty();}) :
            jobs.begin();
        auto activate=[&](Transfer& job,Transfers* pool) {
            auto& meter=job.meter;
            const auto& id=meter.event.packId;
            const auto& manifest=entries.at(id);
            std::osyncstream log(out);
            log << std::emit_on_flush;
            // Transfer workers update the meter of a pack that is not complete.
            const auto lane=pool && !pool->complete(job) ? pool : nullptr;
            try {
                check(stop);
                budget.availableBytes=fs::space(directory).available;
                budget.installationBytes=meter.event.bytesToExtract;
                budget.temporaryBytes=0;
                if (lane) budget.temporaryBytes=lane->left(job);
                else {
                    if (job.error) std::rethrow_exception(job.error);
                    meter.send(Stage::checkingStorage);
                }
                if (manifest.at("type")=="virtual") {
                    auto estimate=providerEstimate(manifest);
                    budget.installationBytes=estimate.storage;
                    budget.temporaryBytes=estimate.temporary;
                    meter.send(Stage::downloading);
                }
                require(budget.fitsStorage(),"Not enough space for pack installation");
                install(registry,manifest,sources[id],offline,stop,log,job,lane);
                if (request && request->pruneReplaced) try {
                    registry.prune(id);
                } catch (const std::exception& error) {
                    // The new revision is in use. A later prune gets the rest.
                    log << "Kept the previous revision of " << id << ": " << error.what() << '\n';
                }
                meter.event.bytesDownloaded=meter.event.bytesToDownload;
                meter.send(Stage::installed);
                done.push_back(id);
                if(report) report->activated.push_back(id);
                if(progress) progress(double(done.size())/pending.size());
            } catch (const std::exception& error) {
                if (lane) {
                    try { lane->settle(job); } catch (...) {}
                }
                meter.send(stop.stop_requested()?Stage::cancelled:Stage::failed,error.what());
                if (pending.size()==1 || stop.stop_requested()) throw;
                log << "Could not install " << id << ": " << error.what() << '\n' << std::flush;
                failed.push_back(id+" ("+error.what()+")");
            }
        };
        try {
            if (jobs.begin()!=local) {
                Transfers pool(capacity,out);
                std::stop_callback cancel(stop,[&]{pool.cancel();});
                std::span<Transfer> queue(jobs.begin(),local);
                U64 remainingInstall=installed;
                for (auto count=queue.size();count;--count) {
                    auto& job=pool.take(queue,directory,remainingInstall);
                    activate(job,&pool);
                    remainingInstall-=job.meter.event.bytesToExtract;
                }
            }
            for (auto it=local;it!=jobs.end();++it) activate(*it,nullptr);
        } catch (...) {
            // Workers have joined. No late progress can overwrite cancellation.
            if (stop.stop_requested()) for (auto& job:jobs) {
                const auto stage=job.meter.event.stage;
                if (stage!=Stage::installed && stage!=Stage::failed && stage!=Stage::cancelled)
                    job.meter.send(Stage::cancelled);
            }
            throw;
        }
        describeViewing(directory,done,entries,console,out);
        if (const auto bytes=console.viewer.empty() ? 0 : registry.retiredBytes())
            out << "Replaced revisions still take " << bytes << " bytes. Delete them with\n  " << console.viewer
                << " --prune-packs\n";
        if (!failed.empty())
            throw std::runtime_error("Not installed: "+join(failed)+". Run the same command again to retry.");
    }
    return 0;
}
} // namespace

api::PackReport manage(const Session& session,const api::PackRequest& request,bool offline,
                       std::stop_token stop,const std::function<void(double)>& progress,std::ostream* log) {
    struct Discard final : std::streambuf {
        int_type overflow(int_type c) override { return traits_type::not_eof(c); }
        std::streamsize xsputn(const char*, std::streamsize n) override {return n;}
    } discard;
    std::ostream out(&discard);
    api::PackReport report;
    if(request.onProgress && !request.preview)
        for(auto& id:request.ids) {
            Progress meter{&request};
            meter.event.packId=id;
            meter.send(Stage::queued);
            meter.send(Stage::resolvingDependencies);
        }
    auto code=execute({},log?*log:out,stop,{},session,&request,&report,progress,offline);
    if (code==agreementRequired) throw std::invalid_argument(std::string(noaaAgreement));
    require(!code,"Pack operation failed");
    return report;
}
void configure(fs::path root,Acquire handler,EnsurePortrayal ensure) {
    application={std::move(root),handler,std::move(ensure),true};
    chart::setPackRoot(application.directory);
}
int run(const std::vector<std::string>& args,std::ostream& out,const std::atomic_bool* cancel,const Console& console) {
    try {
        std::stop_source source;
        std::jthread watcher;
        if (cancel) watcher=std::jthread([&](std::stop_token stop) {
            while (!stop.stop_requested() && !cancel->load()) std::this_thread::sleep_for(100ms);
            if (cancel->load()) source.request_stop();
        });
        return execute(args,out,source.get_token(),console,application);
    } catch (const std::exception& error) {
        out << "Pack operation failed: " << error.what() << '\n';
        return 1;
    }
}
} // namespace chart_api::packs
