#pragma once
#include "hydro/hydro.hpp"
#include <format>

namespace chart::hydro {
// NOAA returns inclusive calendar dates. A long request can fail even when
// each shorter interval is available. Use a bounded retry and confirm explicit product denials.
template<class Fetch>
std::vector<Sample> forecastSamples(const Station& station, std::chrono::sys_days first,
                                    unsigned window, Fetch fetch) {
    using namespace std::chrono;
    if (!window || window>90) throw std::invalid_argument("Invalid forecast window");
    const auto end=first+days(window);
    bool sawSamples=false;
    auto request=[&](sys_days begin, sys_days last) {
        auto rows=parsePredictions(fetch(begin,unsigned((last-begin).count())),station.product);
        sawSamples=true;
        if (rows.front().utc!=begin || rows.back().utc<last || rows.back().utc>=last+days(1))
            throw std::runtime_error("Incomplete NOAA forecast dates");
        return rows;
    };
    try {
        return request(first,end);
    } catch (const std::exception& original) {
        const bool denied=dynamic_cast<const PredictionUnavailable*>(&original)!=nullptr;
        bool absent=false;
        std::vector<Sample> combined;
        for (auto begin=first;begin<=end;) {
            const auto december=sys_days(year_month_day(begin).year()/December/31);
            const auto last=std::min({end,december,begin+days(6)});
            try {
                auto rows=request(begin,last);
                if (!combined.empty() && rows.front().utc!=combined.back().utc+minutes(10))
                    throw std::runtime_error("Non-contiguous NOAA samples");
                combined.insert(combined.end(),rows.begin(),rows.end());
            } catch (const PredictionUnavailable&) {
                absent=true;
            } catch (const std::exception& error) {
                throw std::runtime_error(std::format("NOAA {} bin {} full request: {}. Retry {:%F} through {:%F}: {}",
                    station.id,station.bin,original.what(),begin,last,error.what()));
            }
            begin=last+days(1);
        }
        if (absent && !sawSamples) {
            if (denied) throw;
            // All segments denied the product. Recheck an inconclusive full
            // response before allowing the exporter to retain a denial.
            (void)request(first,end);
        }
        if (absent) throw std::runtime_error("Partial NOAA forecast for "+station.id);
        return combined;
    }
}
}
