#pragma once
#include "hydro/hydro.hpp"
#include "sqlite/sqlite.hpp"
#include <cmath>
#include <numbers>

namespace chart::hydro {
inline bool harmonicPack(sqlite3* db) {
    sqlite::Statement q(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='harmonic_sites'");
    return q.row();
}

// The pack stores SI amplitudes and Greenwich epochs, not dated samples.
// Retrieve annual corrections only for the requested station and UTC years.
inline Series evaluateHarmonics(sqlite3* db,std::int64_t id,Station station,Time now,unsigned span) {
    using namespace std::chrono;
    constexpr double rad=std::numbers::pi/180.;
    const bool flow=station.product==Product::current;
    const bool sub=station.subordinate;
    Series s{std::move(station),Kind::harmonic,{}};
    sqlite::Statement site(db,"SELECT base,datum,mean,ebb,flood,lo_time,hi_time,lo_add,hi_add,"
                              "lo_mul,hi_mul,rise,fall FROM harmonic_sites WHERE id=?");
    site.bind(1,id);
    if (!site.row() || span<1 || span>28) return s;
    // Never present an approximate datum as MLLW.
    if (!flow && site.text(1)!="Mean Lower Low Water") return s;
    const auto ebb=site.integer(3),flood=site.integer(4);
    const bool directional=ebb>=0 && ebb<=360 && flood>=0 && flood<=360;
    if (sub || (flow && !directional)) s.kind=Kind::events;
    struct Term { double amplitude, speed, phase; };
    std::vector<Term> terms;
    const auto begin=floor<days>(now), end=begin+days(span+1);
    const auto mean=site.real(2);
    sys_days origin{};
    int previousYear{};
    double left{},mid{};
    const auto step=minutes(5);
    auto first=begin-days(1);
    auto last=end+days(1);
    // A missing padding year must not discard an otherwise complete query.
    sqlite::Statement range(db,"SELECT min(year),max(year) FROM annual");
    if (!range.row() || range.null(0)) return s;
    const auto earliest=sys_days(year(int(range.integer(0)))/January/1);
    const auto until=sys_days(year(int(range.integer(1))+1)/January/1);
    if (begin<earliest || end>=until) return s;
    first=std::max(first,earliest);
    last=std::min(last,until);
    for (Time t=first;t<=last && t<until;t+=step) {
        const int y=int(year_month_day(floor<days>(t)).year());
        if (y!=previousYear) {
            sqlite::Statement q(db,"SELECT amp*factor,speed,equilibrium-phase FROM terms "
                                   "JOIN annual USING(c) WHERE base=? AND year=? ORDER BY c");
            q.bind(1,site.integer(0)); q.bind(2,y);
            terms.clear();
            while (q.row()) {
                if (terms.size()>=176) throw std::runtime_error("Invalid harmonic terms");
                terms.push_back({q.real(0),rad*q.real(1),rad*q.real(2)});
            }
            if (terms.empty()) return Series{s.station,s.kind,{}};
            previousYear=y;
            origin=sys_days(year(y)/January/1);
        }
        const double h=duration<double,std::ratio<3600>>(t-origin).count();
        double v=mean;
        for (const auto& c:terms) v+=c.amplitude*std::cos(h*c.speed+c.phase);
        if (!std::isfinite(v)) throw std::runtime_error("Invalid harmonic value");
        if (s.kind==Kind::harmonic && t>=begin && t<=end) {
            if (!flow) s.samples.push_back({t,float(v)});
            else {
                const double angle=(v>=0?flood:ebb)*rad;
                s.samples.push_back({t,float(std::abs(v)*std::sin(angle)),float(std::abs(v)*std::cos(angle))});
            }
        }
        // Subordinate corrections apply at individual events only. Do not
        // interpolate a fictitious vector or height between corrected events.
        if (t>=first+2*step) {
            const bool high=mid>left && mid>=v;
            const bool low=mid<left && mid<=v;
            if ((high || low) && (!flow || (high?mid>0:mid<0))) {
                const double shift=.5*(left-v)/(left-2*mid+v);
                auto time=t-step+seconds(std::lround(300*shift));
                double value=mid+.25*(v-left)*shift;
                if (sub) {
                    time+=minutes(site.integer(high?6:5));
                    value=value*site.real(high?10:9)+site.real(high?8:7);
                }
                const auto type=flow?(high?EventType::flood:EventType::ebb):(high?EventType::high:EventType::low);
                if (time>=first && time<=end) s.events.push_back({time,type,float(value)});
            }
            if (flow && (!sub || !site.null(mid<0?11:12)) && ((mid<0 && v>=0) || (mid>0 && v<=0))) {
                auto time=t-step+seconds(std::lround(300*mid/(mid-v)));
                if (sub) time+=minutes(site.integer(mid<0?11:12));
                if (time>=first && time<=end) s.events.push_back({time,EventType::slack,0});
            }
        }
        left=mid;
        mid=v;
    }
    std::ranges::stable_sort(s.events,{},&Event::utc);
    return s;
}
}
