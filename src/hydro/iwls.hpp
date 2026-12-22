#pragma once
#include "hydro/hydro.hpp"
#include <nlohmann/json.hpp>
#include <format>
#include <set>

namespace chart::hydro::iwls {
struct Site {
    Station station;
    std::string key, series;
    bool inactive{};
};

inline std::vector<Site> catalogue(const nlohmann::json& rows) {
    if (!rows.is_array()) throw std::runtime_error("Expected IWLS station inventory");
    std::vector<Site> out;
    std::set<std::string> codes;
    auto identifier=[](const std::string& id) {
        return id.size()==24 && id.find_first_not_of("0123456789abcdef")==id.npos;
    };
    for (const auto& row:rows) {
        for (const auto& ts:row.at("timeSeries")) {
            if (ts.at("code")!="wlp" || ts.at("owner")!="CHS-SHC") continue;
            Site site{{},row.at("id"),ts.at("id")};
            site.inactive=row.contains("operating") && row.at("operating")==false;
            auto& s=site.station;
            s.id=row.at("code");
            s.name=row.at("officialName");
            s.position={row.at("longitude"),row.at("latitude")};
            s.provider=Provider::canada;
            s.reference=site.key+"/"+site.series;
            if (!identifier(site.key) || !identifier(site.series) || s.id.empty() ||
                !codes.insert(s.id).second || s.name.empty() || std::abs(s.position.longitude)>180 ||
                std::abs(s.position.latitude)>90) throw std::runtime_error("Invalid IWLS station "+s.id);
            out.push_back(std::move(site));
        }
    }
    if (out.empty()) throw std::runtime_error("No CHS water-level prediction stations");
    return out;
}

// IWLS returns both endpoints. Some sites (04550) return native 15-minute
// predictions even when five minutes are requested. Keep those rows intact.
inline void append(Series& series, const std::string& id, Time from, Time to, const nlohmann::json& rows) {
    using namespace std::chrono;
    if (!rows.is_array() || to<=from || (to-from)%minutes(10)!=seconds(0))
        throw std::runtime_error("Invalid IWLS prediction window");
    const auto inputStep=rows.size()==std::size_t((to-from)/minutes(5)+1) ? minutes(5) : minutes(15);
    const auto outputStep=std::max(inputStep,minutes(10));
    if ((to-from)%inputStep!=seconds(0) || rows.size()!=std::size_t((to-from)/inputStep+1) ||
        (series.samples.size()>=2 && series.samples[1].utc-series.samples[0].utc!=outputStep))
        throw std::runtime_error("Incomplete IWLS prediction window or changed cadence");
    for (const auto& row:rows) {
        if (row.at("timeSeriesId")!=id || row.at("eventDate")!=std::format("{:%FT%T}Z",from) ||
            row.at("qcFlagCode")!="2" || row.at("reviewed")!=false || !row.at("value").is_number())
            throw std::runtime_error("Changed IWLS prediction identity, quality or time");
        const float value=row.at("value");
        if (!std::isfinite(value) || std::abs(value)>50) throw std::runtime_error("Invalid IWLS level");
        if (from.time_since_epoch()%outputStep==seconds(0)) {
            if (!series.samples.empty() && series.samples.back().utc==from) {
                if (value!=series.samples.back().value) throw std::runtime_error("IWLS boundary revision changed");
            } else {
                if (!series.samples.empty() && series.samples.back().utc+outputStep!=from)
                    throw std::runtime_error("IWLS prediction gap");
                series.samples.push_back({from,value,0});
            }
        }
        from+=inputStep;
    }
}

// Empty arrays are inconclusive on their own. Require two disjoint
// confirmations of each empty interval and an explicitly inactive station.
// A partial series must never be mistaken for an unavailable forecast.
template<class Fetch>
Series forecast(const Site& site, Time start, unsigned window, Fetch fetch) {
    using namespace std::chrono;
    if (!window || window>90 || start!=floor<days>(start))
        throw std::runtime_error("Invalid IWLS prediction window");
    Series series{site.station,Kind::prediction,{}};
    bool empty=false;
    for (unsigned offset=0;offset<window;offset+=30) {
        const Time from=start+days(offset), to=start+days(std::min(window,offset+30));
        try {
            const auto rows=fetch(from,to);
            if (rows.is_array() && rows.empty() && site.inactive && series.samples.empty()) {
                const auto middle=from+(to-from)/2;
                for (Time begin:{from,middle}) {
                    const auto check=fetch(begin,begin==from?middle:to);
                    if (!check.is_array() || !check.empty())
                        throw std::runtime_error("Unconfirmed empty IWLS interval");
                }
                empty=true;
                continue;
            }
            if (empty) throw std::runtime_error("Partial IWLS forecast");
            append(series,site.series,from,to,rows);
        } catch (const std::exception& e) {
            throw std::runtime_error("IWLS "+site.station.id+" day "+std::to_string(offset)+": "+e.what());
        }
    }
    return series;
}
}
