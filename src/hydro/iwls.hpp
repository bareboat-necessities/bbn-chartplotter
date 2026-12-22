#pragma once
#include "hydro/hydro.hpp"
#include <nlohmann/json.hpp>
#include <format>
#include <set>

namespace chart::hydro::iwls {
struct Site {
    Station station;
    std::string key, series;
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

// IWLS returns both endpoints. Keep a ten-minute grid using actual predictions,
// with no interpolation across holes and no substitution of observations.
inline void append(Series& series, const std::string& id, Time from, Time to, const nlohmann::json& rows) {
    using namespace std::chrono;
    if (!rows.is_array() || to<=from || (to-from)%minutes(10)!=seconds(0) ||
        rows.size()!=std::size_t((to-from)/minutes(5)+1))
        throw std::runtime_error("Incomplete IWLS prediction window");
    for (const auto& row:rows) {
        if (row.at("timeSeriesId")!=id || row.at("eventDate")!=std::format("{:%FT%T}Z",from) ||
            row.at("qcFlagCode")!="2" || row.at("reviewed")!=false || !row.at("value").is_number())
            throw std::runtime_error("Changed IWLS prediction identity, quality or time");
        const float value=row.at("value");
        if (!std::isfinite(value) || std::abs(value)>50) throw std::runtime_error("Invalid IWLS level");
        if (from.time_since_epoch()%minutes(10)==seconds(0)) {
            if (!series.samples.empty() && series.samples.back().utc==from) {
                if (value!=series.samples.back().value) throw std::runtime_error("IWLS boundary revision changed");
            } else {
                if (!series.samples.empty() && series.samples.back().utc+minutes(10)!=from)
                    throw std::runtime_error("IWLS prediction gap");
                series.samples.push_back({from,value,0});
            }
        }
        from+=minutes(5);
    }
}
}
