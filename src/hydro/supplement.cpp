#include "hydro/supplement.hpp"
#include "cache/cache_file.hpp"
#include "sqlite/sqlite.hpp"
#include "serde/binary.hpp"
#include "util/xxhash64.hpp"
#include <format>
#include <thread>

namespace chart::hydro {
using namespace std::chrono;
using namespace std::chrono_literals;

namespace {
auto pathFor(const std::filesystem::path& dir, std::int64_t id, Kind kind) {
    return dir / "noaa" / std::format("{}-{}.bin",id,int(kind));
}

std::uint64_t hash(serde::View bytes) {
    Xxh64 h;
    h.add(bytes.data(),bytes.size());
    return h.value();
}

void decode(serde::View bytes, Series& s, Kind kind) {
    serde::Reader reader(bytes);
    if (kind == Kind::observation) {
        ObservedLevel observed{Time(seconds(reader.integer())),reader.fixed<float>(),
            std::string(reader.text()),std::string(reader.text())};
        reader.finish();
        s.observed = std::move(observed);
    } else {
        std::vector<Event> events;
        for (auto n=reader.count(); n; --n) {
            events.push_back({Time(seconds(reader.integer())),EventType(reader.byte()),reader.fixed<float>()});
        }
        reader.finish();
        s.events = std::move(events);
    }
}

serde::Buffer encode(std::string_view json,const Station& station, Kind kind) {
    serde::Writer w(1<<18);
    if (kind == Kind::observation) {
        auto v = parseObservation(json,station.id);
        w.integer(v.utc.time_since_epoch().count());
        w.fixed(v.metres);
        w.text(v.quality);
        w.text(v.flags);
    } else {
        auto events = parseEvents(json,station.product);
        w.count(events.size());
        for (const auto& e : events) {
            w.integer(e.utc.time_since_epoch().count());
            w.byte(std::uint8_t(e.type));
            w.fixed(e.value);
        }
    }
    return std::move(w).take();
}
}

void supplement(sqlite3* db,const std::filesystem::path& dir,std::int64_t id,Series& s,
                Request request,Time now,std::stop_token stop,bool observations) {
    const bool tide = s.station.product == Product::tide;
    for (auto kind : {Kind::observation,Kind::events}) {
        if (kind==Kind::observation && (!observations || !tide || s.station.subordinate)) continue;
        auto path = pathFor(dir,id,kind);
        sqlite::Statement q(db,"SELECT checked,checksum FROM supplemental WHERE station=? AND kind=?");
        q.bind(1,id);
        q.bind(2,int(kind));
        if (q.row()) {
            const auto checked = Time(seconds(q.integer(0)));
            const auto checksum = std::uint64_t(q.integer(1));
            q.reset();
            try {
                auto bytes = readWholeFile(path,1<<18);
                if (checksum==hash(bytes)) {
                    decode(bytes,s,kind);
                    if (kind==Kind::observation && checked+15min>now) continue;
                    if (kind==Kind::events && !s.events.empty() &&
                        s.events.back().utc >= floor<days>(now)+days(request.days)) continue;
                }
            } catch (const std::runtime_error&) {
                // Missing or interrupted write. Retry only on an online request.
            }
        }
        if (request.offline || stop.stop_requested()) continue;
        std::string url = "https://api.tidesandcurrents.noaa.gov/api/prod/datagetter?"
            "application=BBN_Chartplotter&time_zone=gmt&format=json&station="+s.station.id;
        if (kind == Kind::observation) url += "&product=water_level&date=latest&datum=MLLW&units=metric";
        else {
            const auto first = floor<days>(now);
            url += std::format("&begin_date={:%Y%m%d}&end_date={:%Y%m%d}",first-days(1),first+days(request.days));
            url += tide ? "&product=predictions&interval=hilo&datum=MLLW&units=metric" :
                std::format("&product=currents_predictions&interval=max_slack&units=english&bin={}",s.station.bin);
        }
        try {
            std::this_thread::sleep_for(250ms);
            auto bytes = encode(fetchProduct(dir,url,stop),s.station,kind);
            publishFile(path,{bytes},true);
            sqlite::Statement put(db,"INSERT OR REPLACE INTO supplemental VALUES(?,?,?,?)");
            put.bind(1,id); put.bind(2,int(kind)); put.bind(3,now.time_since_epoch().count());
            put.bind(4,std::bit_cast<std::int64_t>(hash(bytes)));
            put.run();
            decode(bytes,s,kind);
        } catch (const std::exception&) {
            // A station without observations must still expose valid predictions.
        }
    }
    if (s.observed && !s.observed->recent(now)) s.observed.reset();
}
}
