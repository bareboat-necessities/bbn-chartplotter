#include "hydro/packed_harmonics.hpp"
#include "hydro/civil_time.hpp"
#include "charts/pack_roots.hpp"
#include "hydro/hydro.hpp"
#include <chart_api/chart/chartplotter.hpp>
#include "hydro/iwls.hpp"
#include "hydro/forecast_availability.hpp"
#include "downloader/pack_retry.hpp"
#include "hydro/forecast_samples.hpp"
#include "hydro/worker.hpp"
#include "hydro/supplement.hpp"
#include "cache/cache_lock.hpp"
#include <atomic>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <thread>

int main(int argc, char** argv) {
    using namespace chart::hydro;
    using namespace std::chrono;
    auto check = [](bool ok) { if (!ok) throw std::runtime_error("Hydro fixture failed"); };
    {
        auto db=sqlite::open(":memory:",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),R"(
            CREATE TABLE harmonic_sites(id,base,datum,mean,ebb,flood,lo_time,hi_time,lo_add,hi_add,lo_mul,hi_mul,rise,fall);
            INSERT INTO harmonic_sites VALUES(1,1,'Mean Lower Low Water',1,270,90,0,0,0,0,1,1,0,0),
                (2,1,'Mean Lower Low Water',1,270,90,-10,30,0,1,1,2,0,0),
                (3,1,'Unknown',0,270,90,0,0,0,0,1,1,0,0);
            CREATE TABLE terms(base,c,amp,phase);
            INSERT INTO terms VALUES(1,0,2,0);
            CREATE TABLE annual(year,c,speed,equilibrium,factor);
            INSERT INTO annual VALUES(2026,0,30,0,1),(2027,0,30,0,1);
        )");
        const auto start=sys_days{2026y/December/31};
        Station site{};
        auto levels=evaluateHarmonics(db.get(),1,site,start,1);
        check(levels.at(start)->value==3 && levels.at(start+6h)->value==-1 &&
              levels.at(start+24h)->value==3);
        for (auto day:{sys_days{2026y/January/1},sys_days{2027y/December/29}})
            check(evaluateHarmonics(db.get(),1,site,day,1).samples.size()==577);
        site.subordinate=true;
        auto sub=evaluateHarmonics(db.get(),2,site,start,1);
        check(sub.samples.empty() && sub.nextEvent(start) && sub.nextEvent(start)->utc==start+30min &&
              sub.nextEvent(start)->value==7);
        site.subordinate=false;
        site.product=Product::current;
        auto flow=evaluateHarmonics(db.get(),3,site,start,1);
        check(flow.at(start)->value==2 && flow.at(start+6h)->value==-2 &&
              flow.nextEvent(start) && flow.nextEvent(start)->type==EventType::slack);
        check(evaluateHarmonics(db.get(),3,site,start+days(730),1).samples.empty());
        site.subordinate=true;
        auto slack=[](const Event& e){return e.type==EventType::slack;};
        check(std::ranges::any_of(evaluateHarmonics(db.get(),3,site,start,1).events,slack));
        sqlite::execute(db.get(),"UPDATE harmonic_sites SET rise=NULL,fall=NULL WHERE id=3");
        const auto missing=evaluateHarmonics(db.get(),3,site,start,1);
        check(!missing.events.empty() && std::ranges::none_of(missing.events,slack));
    }
    auto stations = parseCatalogue(R"({"count":1,"stations":[{"id":"T","name":"Channel","lng":179.999,"lat":45,"type":"R"}]})",Product::tide);
    auto tide = parsePredictions(R"({"predictions":[{"t":"2026-03-08 06:50","v":"-1.0"},{"t":"2026-03-08 07:00","v":"2.0"}]})",Product::tide);
    auto current = parsePredictions(R"({"current_predictions":{"cp":[{"Time":"2026-01-01 00:00","Speed":1,"Direction":90},{"Time":"2026-01-01 00:10","Speed":1,"Direction":270}]}})",Product::current);
    bool unavailable = false;
    try {
        (void)parsePredictions(R"({"error":{"message":"Currents predictions are not available from the requested station."}})",
                               Product::current);
    } catch (const PredictionUnavailable&) { unavailable = true; }
    check(unavailable);
    check(current[0].value>.51 && current[1].value<-.51);
    auto observation = parseObservation(R"({"metadata":{"id":"T"},"data":[{"t":"2026-03-08 06:50","v":"2.1","q":"p","f":"1,0,0,0"}]})","T");
    check(observation.quality=="p" && observation.recent(observation.utc+15min) && !observation.recent(observation.utc+31min));
    auto events = parseEvents(R"({"current_predictions":{"cp":[{"Time":"2026-01-01 00:00","Type":"slack","Velocity_Major":0},{"Time":"2026-01-01 01:50","Type":"ebb","Velocity_Major":-2}]}})",Product::current);
    check(events[0].type==EventType::slack && events[1].type==EventType::ebb && events[1].value < -1);
    // A truncated full request must retry disjoint dates across New Year.
    const auto today = sys_days{2026y/December/31};
    Station malakal{"1841275","Malakal Harbor",{},Product::tide,0,std::nullopt};
    malakal.subordinate = true;
    int sampleRequests{};
    auto sampleDay=[](sys_days day) {
        nlohmann::json result={{"predictions",nlohmann::json::array()}};
        for (int m=0;m<1440;m+=10)
            result["predictions"].push_back({{"t",std::format("{:%F %R}",Time(day+minutes(m)))},{"v",1}});
        return result.dump();
    };
    auto recoveredSamples=forecastSamples(malakal,today,1,[&](sys_days day,unsigned span) {
        if (++sampleRequests==1) return std::string("{}");
        check(span==0);
        return sampleDay(day);
    });
    check(sampleRequests==3 && recoveredSamples.size()==288 &&
          recoveredSamples.back().utc==today+48h-10min);
    bool gapRejected=false;
    try {
        (void)forecastSamples(malakal,today,1,[&](sys_days day,unsigned) {
            return day==today ? sampleDay(day) : std::string("{}");
        });
    } catch(const std::runtime_error& e) {
        gapRejected=std::string(e.what()).find(malakal.id)!=std::string::npos;
    }
    check(gapRejected);
    int requests{};
    auto recovered = forecastEvents(malakal,today,2,[&](const std::string& url) -> std::string {
        check(url.find("station=1841275")!=std::string::npos && url.find("interval=hilo")!=std::string::npos);
        switch (++requests) {
        case 1:
            check(url.find("begin_date=20261230&end_date=20270102")!=std::string::npos);
            return R"({"predictions":[{"t":"2026-12-30 01:00","v":"1","type":"H"}]})";
        case 2:
            check(url.find("begin_date=20261230&end_date=20261231")!=std::string::npos);
            return R"({"predictions":[{"t":"2026-12-30 01:00","v":"1","type":"H"},{"t":"2026-12-31 13:00","v":"0","type":"L"}]})";
        default:
            check(url.find("begin_date=20270101&end_date=20270102")!=std::string::npos);
            return R"({"predictions":[{"t":"2027-01-01 01:00","v":"1","type":"H"},{"t":"2027-01-02 13:00","v":"0","type":"L"}]})";
        }
    });
    check(requests==3 && recovered.size()==4 && recovered.back().utc==today+61h);
    bool rejectedForecast{};
    try {
        (void)forecastEvents(malakal,today,90,[](const std::string&) {
            return R"({"error":{"message":"unavailable station"}})";
        });
    } catch (const std::runtime_error& e) {
        rejectedForecast = std::string_view(e.what()).find("unavailable station")!=std::string_view::npos;
    }
    check(rejectedForecast);
    const std::string noProduct = R"({"error":{"message":"No Predictions data was found. Please make sure the Datum input is valid."}})";
    requests=0;
    bool confirmedMissing{};
    try {
        (void)forecastEvents(malakal,today,90,[&](const std::string&) { ++requests; return noProduct; });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==6);
    // CI saw an inconclusive 90-day response for 1841275 followed by an
    // explicit MLLW denial. A single failed segment is never enough.
    requests=0;
    confirmedMissing=false;
    try {
        (void)forecastEvents(malakal,today,90,[&](const std::string& url) {
            if (++requests==1) return std::string("{}");
            if (requests==7) check(url.find("begin_date=20261230&end_date=20270331")!=std::string::npos);
            return noProduct;
        });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==7);
    auto mustReject=[&](auto request) {
        bool failed=false;
        try { request(); }
        catch (const PredictionUnavailable&) { throw; }
        catch (const std::runtime_error&) { failed=true; }
        check(failed);
    };
    requests=0;
    mustReject([&] {
        forecastEvents(malakal,today,2,[&](const std::string&) {
            if (++requests==1) return std::string(R"({"predictions":[{"t":"2026-12-30 01:00","v":"1","type":"H"}]})");
            return noProduct;
        });
    });
    requests=0;
    mustReject([&] {
        forecastEvents(malakal,today,2,[&](const std::string&) {
            ++requests;
            return requests==1 || requests==4 ? std::string(R"({"error":{"message":"temporary"}})") : noProduct;
        });
    });
    check(requests==4);
    const auto christmas=parseEvents(R"({"predictions":[
        {"t":"2027-01-15 22:40","v":"0.09","type":"H"},
        {"t":"2027-01-15 22:10","v":"0.035","type":"L"}]})",Product::tide);
    check(christmas.size()==2 && christmas[1].utc-christmas[0].utc==30min &&
          christmas[0].type==EventType::low && christmas[0].value==0.035f &&
          christmas[1].type==EventType::high && christmas[1].value==0.09f);
    mustReject([]{
        (void)parseEvents(R"({"predictions":[
            {"t":"2027-01-15 22:40","v":"0.09","type":"H"},
            {"t":"2027-01-15 22:40","v":"0.035","type":"L"}]})",Product::tide);
    });
    Station paired=malakal;
    paired.id="TEC4769";
    const auto together=forecastEvents(paired,sys_days{2027y/February/22},1,[](const std::string&) {
        return std::string(R"({"predictions":[
            {"t":"2027-02-21 21:03","v":"0.104","type":"L"},
            {"t":"2027-02-22 19:35","v":"0.137","type":"L"},
            {"t":"2027-02-22 19:35","v":"0.32","type":"H"},
            {"t":"2027-02-23 02:03","v":"0.15","type":"L"}]})");
    });
    check(together.size()==4 && together[1].utc==together[2].utc &&
          together[1].type==EventType::low && together[1].value==0.137f &&
          together[2].type==EventType::high && together[2].value==0.32f);
    mustReject([]{
        (void)parseEvents(R"({"predictions":[
            {"t":"2027-02-22 19:35","v":"0.12","type":"L"},
            {"t":"2027-02-22 19:35","v":"0.13","type":"L"}]})",Product::tide,true);
    });
    mustReject([]{
        (void)parseEvents(R"({"predictions":[
            {"t":"2027-02-22 19:35","v":"0.12","type":"L"},
            {"t":"2027-02-22 19:35","v":"0.32","type":"H"},
            {"t":"2027-02-22 19:35","v":"0.12","type":"L"}]})",Product::tide,true);
    });
    auto currentPair=paired;
    currentPair.product=Product::current;
    currentPair.id="ACT1466";
    currentPair.bin=1;
    const auto currents=forecastEvents(currentPair,sys_days{2027y/January/17},1,[](const std::string&) {
        return std::string(R"({"current_predictions":{"cp":[
            {"Time":"2027-01-17 23:30","Type":"slack","Velocity_Major":0},
            {"Time":"2027-01-17 23:30","Type":"ebb","Velocity_Major":-0.18},
            {"Time":"2027-01-17 10:12","Type":"flood","Velocity_Major":0.12},
            {"Time":"2027-01-18 06:31","Type":"slack","Velocity_Major":0}]}})");
    });
    check(currents.size()==4 && currents[0].type==EventType::flood &&
          currents[1].utc==currents[2].utc && currents[1].type==EventType::slack &&
          currents[2].type==EventType::ebb && currents[2].value<0);
    mustReject([]{
        (void)parseEvents(R"({"current_predictions":{"cp":[
            {"Time":"2027-01-17 23:30","Type":"ebb","Velocity_Major":-0.18},
            {"Time":"2027-01-17 23:30","Type":"flood","Velocity_Major":0.18}]}})",Product::current,true);
    });
    const std::string weak=R"({"current_predictions":{"units":"feet, knots","cp":"Currents are weak and variable"}})";
    // Mixed errors and data cannot prove that a product is unavailable.
    const auto mixedError = R"({"error":{"message":"Currents predictions are not available from the requested station."},"current_predictions":{"cp":[]}})";
    mustReject([&]{ (void)parseEvents(mixedError,Product::current); });
    mustReject([&]{ (void)parsePredictions(mixedError,Product::current); });
    auto bos=currentPair;
    bos.id="BOS1104";
    bos.subordinate=false;
    requests=0;
    mustReject([&] {
        forecastEvents(bos,today,90,[&](const std::string&) -> std::string {
            ++requests;
            throw std::runtime_error("HTTP 403");
        });
    });
    check(requests==2);
    requests=0;
    confirmedMissing=false;
    try {
        (void)forecastSamples(bos,sys_days{2026y/December/22},27,[&](sys_days,unsigned) {
            ++requests;
            return weak;
        });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==6);
    requests=0;
    confirmedMissing=false;
    try {
        (void)forecastEvents(bos,today,90,[&](const std::string&) { ++requests; return weak; });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==6);
    mustReject([]{
        (void)parsePredictions(R"({"current_predictions":{"units":"feet, knots","cp":"temporary"}})",Product::current);
    });
    Station eugene=malakal;
    eugene.id="8764311";
    eugene.subordinate=false;
    requests=0;
    confirmedMissing=false;
    try {
        forecastSamples(eugene,today,90,[&](sys_days,unsigned){ ++requests; return noProduct; });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==15);
    mustReject([&] {
        forecastSamples(eugene,today,1,[&](sys_days day,unsigned) {
            return day==today ? noProduct : sampleDay(day);
        });
    });
    mustReject([&] { (void)parsePredictions(noProduct,Product::current); });
    Station currentSite=malakal;
    currentSite.product=Product::current;
    currentSite.subordinate=false;
    requests=0;
    confirmedMissing=false;
    try {
        forecastSamples(currentSite,today,1,[&](sys_days,unsigned) -> std::string {
            if (++requests==1) throw std::runtime_error("temporary failure");
            return R"({"error":{"message":"Currents predictions are not available from the requested station."}})";
        });
    } catch (const PredictionUnavailable&) { confirmedMissing=true; }
    check(confirmedMissing && requests==4);
    requests=0;
    bool rejectedPartial{};
    try {
        (void)forecastEvents(malakal,today,2,[&](const std::string&) -> std::string {
            if (++requests<3) return noProduct;
            return R"({"predictions":[{"t":"2027-01-01 01:00","v":"1","type":"H"},{"t":"2027-01-02 13:00","v":"0","type":"L"}]})";
        });
    } catch (const PredictionUnavailable&) { throw; }
      catch (const std::runtime_error&) { rejectedPartial=true; }
    check(rejectedPartial);
    Series subordinate{};
    subordinate.kind=Kind::events;
    subordinate.events=events;
    check(!subordinate.at(events.front().utc) && subordinate.nextEvent(events.front().utc)==&subordinate.events[1]);
    check(!subordinate.nextEvent(events.back().utc));
    Series data{stations.front(),Kind::prediction,tide};
    if (argc == 3 && std::string_view(argv[1]) == "--pack-reference") {
        ingest(argv[2],Product::tide,stations);
        // Fixed UTC epoch and exactly representable floats for all four readers.
        auto forecast = [&](const Station& station) {
            Series series{station,Kind::prediction,{}};
            for (int i=0; i<=90*24*6; ++i) {
                const auto t = sys_seconds{seconds{1767225600}} + minutes{10*i};
                const float signal = float(i%144-72)/64.f;
                if (station.product==Product::tide) series.samples.push_back({t,signal,0.f});
                else series.samples.push_back({t,signal*station.bin,-signal/float(station.bin)});
            }
            save(argv[2],series);
        };
        forecast(stations.front());
        auto bins = parseCatalogue(R"({"count":2,"units":"feet","stations":[
            {"id":"C","name":"Channel","lng":179.999,"lat":45,"type":"R","currbin":1,"depth":10},
            {"id":"C","name":"Channel","lng":179.999,"lat":45,"type":"R","currbin":2,"depth":20}]})",Product::current);
        check(bins.size()==2);
        ingest(argv[2],Product::current,bins);
        for (const auto& bin : bins) forecast(bin);
        // Ship the same synthetic harmonic models to every native consumer.
        // The original sampled predictions remain in this mixed database.
        const auto path=(std::filesystem::path(argv[2])/"hydro"/"hydro.sqlite").string();
        auto db=sqlite::open(path.c_str(),SQLITE_OPEN_READWRITE);
        sqlite::execute(db.get(),R"(
            INSERT INTO stations(id,product,external,bin,name,lon,lat,subordinate,reference) VALUES
                (101,4,'HT',0,'Port',10000000,20000000,0,''),
                (102,4,'HS',0,'Pier',10000000,20000000,1,'HT'),
                (103,5,'HC',1,'Stream',10000000,20000000,0,''),
                (104,5,'HX',1,'Inlet',10000000,20000000,1,'HC');
            INSERT INTO bounds SELECT id,lon,lon,lat,lat FROM stations WHERE id BETWEEN 101 AND 104;
            CREATE TABLE harmonic_sites(id INTEGER PRIMARY KEY,base,datum,mean,ebb,flood,lo_time,hi_time,lo_add,hi_add,lo_mul,hi_mul,rise,fall);
            INSERT INTO harmonic_sites VALUES
                (101,101,'Mean Lower Low Water',1,0,0,0,0,0,0,1,1,NULL,NULL),
                (102,101,'Mean Lower Low Water',1,0,0,-10,30,0,1,1,2,NULL,NULL),
                (103,103,'Unknown',0,270,90,0,0,0,0,1,1,NULL,NULL),
                (104,103,'Unknown',0,270,90,0,0,0,0,1,1,NULL,0);
            CREATE TABLE terms(base,c,amp,phase);
            INSERT INTO terms VALUES(101,0,2,0),(103,0,2,0);
            CREATE TABLE annual(year,c,speed,equilibrium,factor);
            INSERT INTO annual VALUES(2026,0,30,0,1),(2027,0,30,0,0.5);
            PRAGMA wal_checkpoint(TRUNCATE);
        )");
        return 0;
    }
    check(data.at(tide[0].utc + 5min)->value == .5 && !data.at(tide[1].utc+1s));
    prepareCivilTime(data,"America/New_York");
    if (!data.offsets.empty()) {
        check(stationClock(data,tide[0].utc,true)=="01:50 EST");
        check(stationClock(data,tide[1].utc,true)=="03:00 EDT");
    }
    auto dir = std::filesystem::temp_directory_path() / ("chart_api-hydro-" + std::to_string(steady_clock::now().time_since_epoch().count()));
    ingest(dir,Product::tide,stations);
    Request request{Product::tide,{-179.999,45},2,true};
    save(dir,data);
    check(prepare(dir,request).stations.empty() || data.at(floor<seconds>(system_clock::now())));
    auto now = floor<seconds>(system_clock::now());
    data.samples = {{now-5min,1},{now+5min,2}};
    save(dir,data);
    auto report = prepare(dir,request);
    check(report.catalogue == 1 && report.stations.size()==1 && report.stations.front().station.distance<200);
    check(report.stations.front().at(now)->value == 1.5);
#ifdef CHART_API_CHART_QUERIES
    {
        chart_api::chart::EngineOptions options;
        options.storage.cacheDirectory = dir;
        options.network.offline = true;
        auto engine=chart_api::chart::Engine::create(options).value();
        engine->start().value();
        const chart_api::chart::GeoPosition p{45,-179.999};
        check(engine->queries().nearestTideStation(p).value().distanceMeters < 200);
        auto prediction = engine->queries().tideAt(p, now).value();
        check(prediction.atTime && prediction.atTime->value == 1.5);
    }
#endif
    {
        // Chart read-ahead starts and stops the loader many times a second.
        // A pass must still start, and finish, while idle keeps changing.
        std::atomic<int> wakes{};
        Worker worker(dir,true,2,Provider::noaa,[&] { ++wakes; });
        const chart::GeoPoint at{-179.999,45};
        worker.request(at,true,false,false);
        std::this_thread::sleep_for(900ms);
        check(!worker.read() && worker.pending());
        auto wait = [&](auto done) {
            const auto deadline = steady_clock::now() + 10s;
            for (bool idle = true; !done() && steady_clock::now() < deadline; idle = !idle) {
                worker.request(at,true,false,idle);
                std::this_thread::sleep_for(100ms);
            }
            check(done());
        };
        // The wake callback runs after the scene is published.
        wait([&] { return !worker.pending() && wakes > 0; });
        const auto scene = worker.read();
        check(scene && scene->tides.stations.size()==1 && scene->currents.stations.empty() && wakes > 0);
        worker.request(at,true,false,false);
        check(!worker.pending() && worker.read()==scene);
        // A new area is pending until its own pass completes.
        worker.request({-170,45},true,false,true);
        check(worker.pending());
        const auto deadline = steady_clock::now() + 10s;
        while (worker.pending() && steady_clock::now() < deadline) std::this_thread::sleep_for(50ms);
        check(!worker.pending() && worker.read()->tides.stations.empty());
    }
    const auto caSites = iwls::catalogue(nlohmann::json::parse(R"([{"id":"aaaaaaaaaaaaaaaaaaaaaaaa","code":"00490",
        "officialName":"Test","latitude":45,"longitude":179.999,"timeSeries":[
        {"code":"wlo"},{"code":"wlp","owner":"CHS-SHC","id":"bbbbbbbbbbbbbbbbbbbbbbbb"}]}])"));
    const auto& site=caSites.at(0);
    Series ca{site.station,Kind::prediction,{}};
    auto first=floor<minutes>(now);
    first-=first.time_since_epoch()%10min;
    nlohmann::json rows=nlohmann::json::array();
    for(int i=0;i<=4;++i)
        rows.push_back({{"eventDate",std::format("{:%FT%T}Z",Time(first+i*5min))},{"value",1.25},
                        {"timeSeriesId",site.series},{"qcFlagCode","2"},{"reviewed",false}});
    iwls::append(ca,site.series,first,first+20min,rows);
    check(ca.samples.size()==3);
    {
        unsigned attempts{};
        std::vector<seconds> delays;
        auto wait=[&](seconds delay){ delays.push_back(delay); };
        check(chart::packRequest([&]{
            if (++attempts<3) throw chart::RetryableDownloadError("429");
            return 7;
        },wait)==7 && delays==std::vector<seconds>{60s,180s});
        attempts=0;
        try {
            chart::packRequest([&]{ ++attempts; throw chart::RetryableDownloadError("503"); },wait);
        } catch (const chart::RetryableDownloadError&) {}
        check(attempts==3);
        attempts=0;
        try { chart::packRequest([&]{ ++attempts; throw std::runtime_error("corrupt tile"); },wait); }
        catch (const std::runtime_error&) {}
        check(attempts==1);
        std::vector<long> waits;
        check(chart::promptRequest([&](long limit) {
            waits.push_back(limit);
            if (waits.size()<3) throw chart::StalledDownload("silent");
            return 7;
        })==7 && waits==std::vector<long>{6,6,12});
        waits.clear();
        try { chart::promptRequest([&](long limit) { waits.push_back(limit); throw chart::StalledDownload("silent"); }); }
        catch (const chart::StalledDownload&) {}
        check(waits==std::vector<long>{6,6,12,12,30});
        waits.clear();
        try { chart::promptRequest([&](long limit) { waits.push_back(limit); throw chart::RetryableDownloadError("503"); }); }
        catch (const chart::RetryableDownloadError&) {}
        check(waits.size()==1);
    }
    {
        auto inactive=site;
        inactive.inactive=true;
        unsigned calls{};
        const auto day=floor<days>(first);
        const auto empty=[&](Time,Time){ ++calls; return nlohmann::json::array(); };
        check(iwls::forecast(inactive,day,90,empty).samples.empty() && calls==9);
        auto rejectsForecast=[&](auto station,auto fetch) {
            try { (void)iwls::forecast(station,day,90,fetch); }
            catch (const std::runtime_error&) { return true; }
            return false;
        };
        check(rejectsForecast(site,empty));
        check(rejectsForecast(inactive,[](Time,Time){return nlohmann::json(nullptr);}));
        check(rejectsForecast(inactive,[&](Time a,Time b){
            return b-a<days(30)?rows:empty(a,b);
        }));
        check(rejectsForecast(inactive,[&](Time a,Time b){
            return a>=day+days(30)?rows:empty(a,b);
        }));
        check(rejectsForecast(inactive,[&](Time a,Time b){
            if (b-a<days(30)) throw std::runtime_error("timeout");
            return empty(a,b);
        }));
    }
    {
        auto db=sqlite::open(":memory:",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),R"(
            CREATE TABLE products(station,kind,path,PRIMARY KEY(station,kind));
            CREATE TABLE files(path PRIMARY KEY);
            CREATE TABLE supplemental(station,kind);
            INSERT INTO supplemental VALUES(1,3),(1,1);
            CREATE TABLE unavailable(station INTEGER PRIMARY KEY,reason TEXT);
            INSERT INTO products VALUES(1,0,'shared'),(2,0,'shared'),(1,1,'observation');
            INSERT INTO files VALUES('shared'),('observation');
        )");
        auto count=[&](const char* sql) {
            sqlite::Statement query(db.get(),sql);
            check(query.row());
            return query.integer(0);
        };
        replaceEventDenials(db.get(),{{1,"no extrema"}});
        check(count("SELECT count(*) FROM reference_event_denials WHERE station=1 AND reason='no extrema'")==1);
        check(count("SELECT count(*) FROM products WHERE station=1 AND kind=0")==1);
        check(count("SELECT count(*) FROM supplemental WHERE kind=3")==0);
        check(count("SELECT count(*) FROM supplemental WHERE kind=1")==1);
        check(count("SELECT count(*) FROM unavailable")==0);
        sqlite::execute(db.get(),"INSERT INTO supplemental VALUES(1,3)");
        bool rolledBack=false;
        try { replaceEventDenials(db.get(),{{1,"new"},{1,"duplicate"}}); } catch (const std::exception&) { rolledBack=true; }
        check(rolledBack && count("SELECT count(*) FROM supplemental WHERE kind=3")==1);
        check(count("SELECT count(*) FROM reference_event_denials WHERE station=1 AND reason='no extrema'")==1);
        replaceEventDenials(db.get(),{});
        check(count("SELECT count(*) FROM reference_event_denials")==0);
        markUnavailable(db.get(),1,"denied");
        markUnavailable(db.get(),1,"denied");
        check(count("SELECT count(*) FROM products WHERE station=1 AND kind=0")==0);
        check(count("SELECT count(*) FROM products")==2);
        check(count("SELECT count(*) FROM supplemental")==1);
        check(count("SELECT count(*) FROM files")==2);
        check(count("SELECT count(*) FROM unavailable")==1);
        sqlite::execute(db.get(),"CREATE TRIGGER fail BEFORE INSERT ON unavailable "
                                 "BEGIN SELECT raise(ABORT,'test rollback'); END");
        bool failed=false;
        try { markUnavailable(db.get(),2,"denied"); } catch (const std::exception&) { failed=true; }
        check(failed && count("SELECT count(*) FROM products WHERE station=2")==1);
        sqlite::execute(db.get(),"DROP TRIGGER fail");
        markUnavailable(db.get(),2,"denied");
        check(count("SELECT count(*) FROM files WHERE path='shared'")==0);
        check(count("SELECT count(*) FROM products WHERE kind=1")==1);
    }
    {
        auto quarter=nlohmann::json::array();
        auto start=floor<days>(first);
        for (int i=0;i<3;++i) {
            auto row=rows[0];
            row["eventDate"]=std::format("{:%FT%T}Z",Time(start+i*15min));
            row["value"]=i;
            quarter.push_back(row);
        }
        Series native{site.station,Kind::prediction,{}};
        iwls::append(native,site.series,start,start+30min,quarter);
        check(native.samples.size()==3 && native.samples[1].utc==start+15min &&
              native.at(start+20min).has_value());
        native.station.provider=Provider::noaa;
        check(!native.at(start+20min));
        native.station.provider=Provider::canada;
        native.samples.erase(native.samples.begin()+1);
        check(!native.at(start+20min));
        bool refusedGap=false;
        quarter.erase(1);
        try { Series bad{}; iwls::append(bad,site.series,start,start+30min,quarter); }
        catch (const std::runtime_error&) { refusedGap=true; }
        check(refusedGap);
    }
    rows[1]["qcFlagCode"]="bad";
    bool refused=false;
    try { Series bad{}; iwls::append(bad,site.series,first,first+20min,rows); }
    catch (const std::runtime_error&) { refused=true; }
    check(refused);
    ingest(dir,Product::tide,{site.station});
    save(dir,ca);
    const auto packs = dir / "packs";
    const auto root = packs / "tides-currents" / "20261221";
    std::filesystem::create_directories(root);
    std::filesystem::rename(dir / "hydro", root / "hydro");
    {
        const auto name = (packs / "registry.sqlite").u8string();
        auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(),"CREATE TABLE active(id TEXT,revision TEXT,manifest TEXT);"
           "CREATE TABLE footprints(n INTEGER PRIMARY KEY,id TEXT);"
           "CREATE VIRTUAL TABLE extent USING rtree(n,w,e,s,north);"
                                "INSERT INTO active VALUES('tides-currents','20261221','{\"version\":5}')");
    }
    {
        const auto file=(root/"hydro/hydro.sqlite").u8string();
        auto mixed=sqlite::open(reinterpret_cast<const char*>(file.c_str()),SQLITE_OPEN_READWRITE);
        sqlite::execute(mixed.get(),"CREATE TABLE harmonic_sites(id INTEGER PRIMARY KEY)");
    }
    chart::setPackRoot(packs);
    check(StationIndex(dir).nearby(request).size()==1);
    auto canadian=request;
    canadian.provider=Provider::canada;
    const auto caPack=prepare(dir,canadian);
    check(caPack.downloaded==0 && caPack.stations.size()==1 &&
          caPack.stations.front().at(now)->value==1.25);
    auto packed = prepare(dir,request);
    check(packed.stations.size()==1 && packed.stations.front().at(now)->value==1.5);
    check(!std::filesystem::exists(dir / "hydro"));
    {
        // Updates replace the pack and delete the old revision during queries.
        std::atomic<bool> updated{};
        std::exception_ptr failure;
        std::jthread updates([&,mounts=chart::currentPacks()] {
            const chart::PackScope scope(mounts);
            try {
                auto installed=root;
                for (int i=0; i<150; ++i) {
                    const auto revision=std::to_string(20261222+i);
                    const auto next=installed.parent_path()/revision;
                    std::filesystem::copy(installed,next,std::filesystem::copy_options::recursive);
                    const auto name=(packs/"registry.sqlite").u8string();
                    auto db=sqlite::open(reinterpret_cast<const char*>(name.c_str()),SQLITE_OPEN_READWRITE);
                    sqlite::execute(db.get(),("UPDATE active SET revision='"+revision+"'").c_str());
                    db.reset();
                    chart::setPackRoot(packs);
                    const chart::CacheLock retired(std::filesystem::path(installed)+=".lease",{});
                    std::filesystem::remove_all(installed);
                    installed=next;
                }
            } catch (...) { failure=std::current_exception(); }
            updated=true;
        });
        while (!updated) {
            check(prepare(dir,request).stations.size()==1);
            check(StationIndex(dir).nearby(request).size()==1);
        }
        updates.join();
        if (failure) std::rethrow_exception(failure);
    }
    ingest(dir,Product::tide,stations);
    data.samples = {{now-5min,2},{now+5min,4}};
    save(dir,data);
    auto merged = prepare(dir,request);
    check(merged.stations.size()==1 && merged.stations.front().at(now)->value==3);
    chart::setPackRoot({});
    std::filesystem::remove_all(dir / "hydro/noaa");
    check(prepare(dir,request).stations.empty());
    std::filesystem::remove_all(dir);
    std::cout << "Hydro fixtures passed\n";
}
