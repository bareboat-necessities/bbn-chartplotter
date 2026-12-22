#include "hydro/supplement.hpp"
#include "cache/cache_file.hpp"
#include "downloader/http_fetch.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <charconv>
#include <format>
#include <numbers>
#include <thread>

namespace chart::hydro {
namespace {
using Json = nlohmann::json;
double number(const Json& item) {
    if (item.is_number()) return item.get<double>();
    const auto& s = item.get_ref<const std::string&>();
    double v{};
    auto [end, ec] = std::from_chars(s.data(), s.data()+s.size(), v);
    if (ec != std::errc{} || end != s.data()+s.size() || !std::isfinite(v))
        throw std::runtime_error("Invalid NOAA number");
    return v;
}

Time timestamp(std::string_view s) {
    using namespace std::chrono;
    int y{}, m{}, d{}, h{}, minuteValue{};
    if (s.size() != 16 || std::sscanf(std::string(s).c_str(), "%4d-%2d-%2d %2d:%2d",
        &y,&m,&d,&h,&minuteValue) != 5 || h < 0 || h > 23 || minuteValue < 0 || minuteValue > 59)
        throw std::runtime_error("Invalid NOAA timestamp");
    year_month_day date{year(y), month(unsigned(m)), day(unsigned(d))};
    if (!date.ok()) throw std::runtime_error("Invalid NOAA day");
    return sys_days(date) + hours(h) + minutes(minuteValue);
}
}

std::vector<Station> parseCatalogue(std::string_view json, Product product) {
    auto data = Json::parse(json);
    const auto& rows = data.at("stations");
    if (!rows.is_array() || rows.empty() || rows.size() != data.at("count").get<std::size_t>())
        throw std::runtime_error("Incomplete NOAA catalogue");
    std::vector<Station> stations;
    for (const auto& row : rows) {
        if (!row.at("lat").is_number() || !row.at("lng").is_number()) continue;
        Station s{};
        s.product = product;
        s.id = row.at("id").get<std::string>();
        s.name = row.at("name").get<std::string>();
        s.position = {number(row.at("lng")), number(row.at("lat"))};
        if (s.id.empty() || s.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-")
                != std::string::npos || std::abs(s.position.latitude)>90 || std::abs(s.position.longitude)>180) continue;
        s.subordinate = row.value("type", "") == "S";
        if (row.contains("reference_id") && row["reference_id"].is_string()) s.reference = row["reference_id"];
        if (product == Product::current) {
            if (!row.contains("currbin") || row["currbin"].is_null()) continue;
            s.bin = int(number(row["currbin"]));
            if (row.contains("depth") && row["depth"].is_number() && data["units"] == "feet")
                s.depthMetres = number(row["depth"]) * .3048;
        }
        stations.push_back(std::move(s));
    }
    if (stations.empty()) throw std::runtime_error("No usable NOAA stations");
    return stations;
}

// For weak currents NOAA supplies a sentence instead of a numeric array.
// Other strings, mixed payloads and malformed responses are not denials.
static const Json& currentRows(const Json& data) {
    const auto& currents=data.at("current_predictions");
    const auto& rows=currents.at("cp");
    if (data.size()==1 && currents.size()==2 && currents.value("units","")=="feet, knots" &&
        rows=="Currents are weak and variable")
        throw PredictionUnavailable("NOAA reports weak and variable currents for this bin");
    if (!rows.is_array()) throw std::runtime_error("Invalid NOAA current prediction array");
    return rows;
}

std::vector<Event> parseEvents(std::string_view json, Product product, bool subordinate) {
    const auto data = Json::parse(json);
    const bool tide = product == Product::tide;
    if (data.contains("error")) {
        const auto message = data.at("error").value("message","");
        if (data.size()==1 && tide && message=="No Predictions data was found. Please make sure the Datum input is valid.")
            throw PredictionUnavailable("NOAA returned no MLLW high/low events for this window");
        if (data.size()==1 && !tide && message=="Currents predictions are not available from the requested station.")
            throw PredictionUnavailable("NOAA does not provide current predictions for this station");
        throw std::runtime_error("NOAA event response: "+data.at("error").dump().substr(0,300));
    }
    const auto& rows = tide ? data.at("predictions") : currentRows(data);
    std::vector<Event> events;
    for (const auto& row : rows) {
        const auto utc = timestamp(row.at(tide ? "t" : "Time").get<std::string>());
        const auto& tag = row.at(tide ? "type" : "Type");
        EventType type;
        if (tide && tag == "H") type = EventType::high;
        else if (tide && tag == "L") type = EventType::low;
        else if (!tide && tag == "slack") type = EventType::slack;
        else if (!tide && tag == "flood") type = EventType::flood;
        else if (!tide && tag == "ebb") type = EventType::ebb;
        else throw std::runtime_error("Unknown NOAA event");
        const auto value = number(row.at(tide ? "v" : "Velocity_Major")) * (tide ? 1. : 1852./3600.);
        if (std::abs(value)>50)
            throw std::runtime_error("Invalid NOAA event sequence");
        events.push_back({utc,type,float(value)});
    }
    if (events.empty()) throw std::runtime_error("No events");
    // Subordinate high and low water offsets can put NOAA's returned rows
    // out of UTC order (e.g. Christmas Bay, 8772132). Keep each time, level
    // and event type together. Never infer a replacement or remove a row.
    if (tide || subordinate) std::ranges::stable_sort(events,{},&Event::utc);
    for (std::size_t i=1;i<events.size();++i) {
        const auto& a=events[i-1];
        const auto& b=events[i];
        if (b.utc>a.utc) continue;
        // TEC4769 reports both low and high at 19:35 UTC on 2027-02-22.
        // ACT1466 bin 1 reports slack and ebb at 23:30 UTC on 2027-01-17.
        // Keep provider order within the minute. For currents, one event
        // must be slack and the other must be a flood or ebb maximum.
        const bool pair=tide ? a.type!=b.type :
            (a.type==EventType::slack)!=(b.type==EventType::slack);
        if (subordinate && pair && a.utc==b.utc && (i==1 || events[i-2].utc!=b.utc)) continue;
        throw std::runtime_error("Invalid NOAA event sequence");
    }
    return events;
}

ObservedLevel parseObservation(std::string_view json, std::string_view station) {
    const auto data = Json::parse(json);
    const auto& id = data.at("metadata").at("id");
    if (!id.is_string() || id.get_ref<const std::string&>() != station) throw std::runtime_error("Wrong observation station");
    const auto& row = data.at("data").at(0);
    auto height = number(row.at("v"));
    if (std::abs(height)>50) throw std::runtime_error("Invalid observed height");
    return {timestamp(row.at("t").get<std::string>()),float(height),
            row.at("q").get<std::string>(),row.at("f").get<std::string>()};
}

std::vector<Sample> parsePredictions(std::string_view json, Product product) {
    auto data = Json::parse(json);
    if (product == Product::tide && data.size()==1 && data.contains("error") &&
        data.at("error").value("message","") == "No Predictions data was found. Please make sure the Datum input is valid.")
        throw PredictionUnavailable("NOAA returned no MLLW samples for this window");
    if (product == Product::current && data.size()==1 && data.contains("error") &&
        data.at("error").value("message","") == "Currents predictions are not available from the requested station.")
        throw PredictionUnavailable("NOAA does not provide current predictions for this station");
    if (data.contains("error"))
        throw std::runtime_error("NOAA prediction response: "+data.at("error").dump().substr(0,300));
    const bool tide = product == Product::tide;
    const auto& rows = tide ? data.at("predictions") : currentRows(data);
    std::vector<Sample> samples;
    for (const auto& r : rows) {
        const auto utc = timestamp(r.at(tide ? "t" : "Time").get<std::string>());
        if (!samples.empty() && utc - samples.back().utc != std::chrono::minutes(10))
            throw std::runtime_error("NOAA time series gap");
        if (tide) {
            double height = number(r.at("v"));
            if (std::abs(height)>50) throw std::runtime_error("Invalid tide height");
            samples.push_back({utc, float(height)});
        } else {
            double speed = number(r.at("Speed")) * 1852 / 3600;
            double direction = number(r.at("Direction"));
            if (speed < 0 || speed > 30 || direction < 0 || direction > 360)
                throw std::runtime_error("Invalid tidal current");
            const auto angle = direction * std::numbers::pi / 180.;
            samples.push_back({utc,float(speed * std::sin(angle)),float(speed * std::cos(angle))});
        }
    }
    if (samples.size()<2) throw std::runtime_error("Missing NOAA predictions");
    return samples;
}

std::string retrieve(const std::filesystem::path& dir, Product product, const Station* station,
                     Time start, unsigned days, std::stop_token stop) {
    const bool tide = product == Product::tide;
    std::string url = "https://api.tidesandcurrents.noaa.gov/";
    if (!station) url += std::string("mdapi/prod/webapi/stations.json?type=") +
        (tide ? "tidepredictions" : "currentpredictions");
    else {
        url += std::format("api/prod/datagetter?application=BBN_Chartplotter&time_zone=gmt&format=json"
            "&interval=10&station={}&begin_date={:%Y%m%d}&end_date={:%Y%m%d}&product=",
            station->id, start, start + std::chrono::days(days));
        url += tide ? "predictions&datum=MLLW&units=metric" :
            std::format("currents_predictions&units=english&vel_type=speed_dir&bin={}", station->bin);
    }
    return fetchProduct(dir,url,stop);
}

std::string fetchProduct(const std::filesystem::path& dir, const std::string& url, std::stop_token stop) {
    constexpr auto limit = 12u << 20;
    StagedFile file(dir / "response.json");
    for (int attempt = 0; ; ++attempt) {
        try {
            fetchHttps(url, file.path(), limit, stop, 30, "application/json");
            break;
        } catch (const RetryableDownloadError&) {
            if (attempt || stop.stop_requested()) throw;
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
    }
    auto bytes = readWholeFile(file.path(), limit);
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}
}
