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
std::string eventUrl(const Station& station, sys_days first, sys_days last) {
    auto url = "https://api.tidesandcurrents.noaa.gov/api/prod/datagetter?"
        "application=BBN_Chartplotter&time_zone=gmt&format=json&station="+station.id+
        std::format("&begin_date={:%Y%m%d}&end_date={:%Y%m%d}",first,last);
    url += station.product==Product::tide ? "&product=predictions&interval=hilo&datum=MLLW&units=metric" :
        std::format("&product=currents_predictions&interval=max_slack&units=english&bin={}",station.bin);
    return url;
}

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

serde::Buffer encode(std::string_view json,const Station& station, Kind kind,
                     const std::vector<Event>* forecast = nullptr) {
    serde::Writer w(1<<18);
    if (kind == Kind::observation) {
        auto v = parseObservation(json,station.id);
        w.integer(v.utc.time_since_epoch().count());
        w.fixed(v.metres);
        w.text(v.quality);
        w.text(v.flags);
    } else {
        const auto parsed = forecast ? std::vector<Event>{} : parseEvents(json,station.product,station.subordinate);
        const auto& events = forecast ? *forecast : parsed;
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

// A failed long response must never become a partial offline forecast. Retry
// with disjoint inclusive UTC date ranges, checking each before saving anything.
std::vector<Event> forecastEvents(const Station& station, Time now, unsigned window, const EventFetch& fetch) {
    if (!window || window>90) throw std::invalid_argument("Invalid NOAA event window");
    const auto today = floor<days>(now);
    const auto end = today+days(window);
    bool sawEvents = false;
    auto request = [&](sys_days first, sys_days last) {
        auto events = parseEvents(fetch(eventUrl(station,first,last)),station.product,station.subordinate);
        sawEvents = true;
        if (events.front().utc<first || events.front().utc>=first+days(2) ||
            events.back().utc<last-days(1) || events.back().utc>=last+days(1))
            throw std::runtime_error("Incomplete NOAA event dates");
        return events;
    };
    auto validate = [&](const std::vector<Event>& events) {
        if (events.empty() || events.back().utc<=now || events.back().utc<end-days(1))
            throw std::runtime_error("Missing future NOAA events");
        for (std::size_t i=1; i<events.size(); ++i)
            // parseEvents already validated same-minute pairs. Segments
            // cover disjoint UTC dates, so ties cannot span two requests.
            if (events[i].utc<events[i-1].utc || events[i].utc-events[i-1].utc>days(2))
                throw std::runtime_error("Discontinuous NOAA event sequence");
    };
    try {
        auto events = request(today-days(1),end);
        validate(events);
        return events;
    } catch (const std::exception& original) {
        // Only a consistent provider denial for the whole range and every
        // segment is an unavailable product. Mixed answers are incomplete.
        const bool denied = dynamic_cast<const PredictionUnavailable*>(&original)!=nullptr;
        std::vector<Event> events;
        bool missingSegment = false;
        for (auto first=today-days(1); first<=end;) {
            const auto yearEnd = sys_days(year_month_day(first).year()/December/31);
            const auto last = std::min({end,yearEnd,first+days(26)});
            try {
                auto part = request(first,last);
                events.insert(events.end(),part.begin(),part.end());
            } catch (const PredictionUnavailable&) {
                missingSegment = true;
            } catch (const std::exception& error) {
                throw std::runtime_error(std::format("Full request: {}. Retry {:%F} through {:%F}: {}",
                                                      original.what(),first,last,error.what()));
            }
            first=last+days(1);
        }
        if (!sawEvents && missingSegment) {
            if (denied) throw;
            // The first response may have been a transport failure or malformed
            // JSON. Require an explicit full-range denial as well as every
            // segment before marking the product unavailable.
            (void)request(today-days(1),end);
        }
        if (missingSegment) throw std::runtime_error("Partial NOAA event coverage");
        validate(events);
        return events;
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
        // Prepared snapshots require a freshly validated window. The viewer
        // can reuse its local cache, including on offline requests.
        if ((observations || request.offline) && q.row()) {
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
        try {
            const auto fetch = [&](const std::string& target) {
                if (stop.stop_requested()) throw std::runtime_error("NOAA request stopped");
                std::this_thread::sleep_for(250ms);
                return fetchProduct(dir,target,stop);
            };
            auto bytes = [&] {
                if (!observations && kind==Kind::events) {
                    auto forecast = forecastEvents(s.station,now,request.days,fetch);
                    return encode({},s.station,kind,&forecast);
                }
                const auto day = floor<days>(now);
                const auto url = kind==Kind::events ? eventUrl(s.station,day-days(1),day+days(request.days)) :
                    "https://api.tidesandcurrents.noaa.gov/api/prod/datagetter?"
                    "application=BBN_Chartplotter&time_zone=gmt&format=json&station="+s.station.id+
                    "&product=water_level&date=latest&datum=MLLW&units=metric";
                return encode(fetch(url),s.station,kind);
            }();
            publishFile(path,{bytes},true);
            sqlite::Statement put(db,"INSERT OR REPLACE INTO supplemental VALUES(?,?,?,?)");
            put.bind(1,id); put.bind(2,int(kind)); put.bind(3,now.time_since_epoch().count());
            put.bind(4,std::bit_cast<std::int64_t>(hash(bytes)));
            put.run();
            decode(bytes,s,kind);
        } catch (const PredictionUnavailable&) {
            if (!observations) throw;
        } catch (const std::exception& e) {
            if (!observations)
                throw std::runtime_error("NOAA events for "+s.station.id+" bin "+std::to_string(s.station.bin)+": "+e.what());
            // A station without observations must still expose valid predictions.
        }
    }
    if (s.observed && !s.observed->recent(now)) s.observed.reset();
}
}
