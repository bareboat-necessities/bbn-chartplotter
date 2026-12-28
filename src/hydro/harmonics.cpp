#include "hydro/hydro.hpp"
#include "cache/cache_lock.hpp"
#include <numbers>
#include <mutex>
#ifdef CHART_API_TCD
#include <tcd.h>
#endif

namespace chart::hydro {
#ifdef CHART_API_TCD
namespace {
using namespace std::chrono;
struct Constituent {
    double rate, amplitude, phase;
};

std::vector<Sample> calculate(const TIDE_RECORD& record, const DB_HEADER_PUBLIC& header, unsigned window) {
    // Only reference water-level records with an explicit MLLW datum arrive here.
    const auto begin = floor<days>(system_clock::now());
    const auto end = begin + days(window+1);
    const double unit = std::string_view(get_level_units(record.level_units)) == "feet" ? .3048 : 1.;
    const int offset = (record.zone_offset/100)*60 + record.zone_offset%100;
    const auto radians = std::numbers::pi/180.;
    std::vector<Sample> samples;
    std::vector<Constituent> terms;
    sys_days origin{};
    int lastYear{};
    for (Time t=begin; t<end; t+=minutes(10)) {
        const int y = int(year_month_day(floor<days>(t)).year());
        if (y != lastYear) {
            const int index = y - header.start_year;
            if (index < 0 || unsigned(index)>=header.number_of_years)
                throw std::runtime_error("Outside harmonic table validity");
            origin = sys_days(year(y)/January/1);
            lastYear = y;
            terms.clear();
            for (unsigned i=0; i<header.constituents; ++i) {
                if (record.amplitude[i] <= 0) continue;
                terms.push_back({get_speed(i)*radians, record.amplitude[i]*get_node_factor(i,index),
                    (get_equilibrium(i,index)-record.epoch[i])*radians});
            }
            if (terms.empty()) throw std::runtime_error("No usable tidal constituents");
        }
        const double hours = duration<double,std::ratio<3600>>(t-origin+minutes(offset)).count();
        double level = record.datum_offset;
        for (const auto& c : terms) level += c.amplitude*std::cos(hours*c.rate+c.phase);
        samples.push_back({t,float(level*unit)});
    }
    return samples;
}
}
unsigned prepareHarmonics(const std::filesystem::path& cache, const std::filesystem::path& tcd, Request r) {
    static std::mutex tcdMutex;
    std::lock_guard guard(tcdMutex);
    if (r.days<1 || r.days>28 || r.product!=Product::tide)
        throw std::invalid_argument("TCD requires a 1-28 day water level request");
    CacheLock lock(cache/"hydro/prepare.lock",{});
    auto file = tcd.string();
    if (!open_tide_db(file.data())) throw std::runtime_error("Cannot open harmonic database");
    struct Close { ~Close() { close_tide_db(); } } closer;
    const auto header = get_tide_db_header();
    TIDE_RECORD record{};
    if (header.constituents > std::size(record.amplitude)) throw std::runtime_error("Unsupported constituent count");
    std::vector<Station> rows;
    for (unsigned i=0; i<header.number_of_records; ++i) {
        if (read_tide_record(i,&record)<0) throw std::runtime_error("Short TCD database");
        if (record.header.record_type != 1) continue;
        const std::string_view unit(get_level_units(record.level_units));
        if (unit != "feet" && unit != "meters" && unit != "metres") continue;
        const std::string_view datum(get_datum(record.datum));
        if (datum.find("Mean Lower Low Water")==datum.npos && datum!="MLLW") continue;
        Station s{};
        s.provider = Provider::xtide;
        s.id = std::to_string(i);
        s.name = record.header.name;
        s.position = {record.header.longitude,record.header.latitude};
        rows.push_back(std::move(s));
    }
    ingest(cache,Product::tide,rows);
    r.provider = Provider::xtide;
    auto nearby = StationIndex(cache).nearby(r);
    for (const auto& s : nearby) {
        if (read_tide_record(std::stoi(s.id),&record)<0) throw std::runtime_error("Missing harmonic record");
        save(cache,Series{s,Kind::harmonic,calculate(record,header,r.days)});
    }
    return unsigned(nearby.size());
}
#else
unsigned prepareHarmonics(const std::filesystem::path&, const std::filesystem::path&, Request) {
    throw std::runtime_error("Build with libtcd and -DCHART_API_TCD=ON to read TCD harmonics");
}
#endif
}
