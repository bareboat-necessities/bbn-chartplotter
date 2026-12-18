#include "hydro/hydro.hpp"
#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "downloader/http_fetch.hpp"
#include <charconv>

namespace chart::hydro {
// The Canadian open station inventory is a separate product from IWLS.
std::vector<Station> canadianStations(std::string_view csv) {
    std::vector<Station> out;
    auto number = [](std::string_view v) {
        double value{};
        auto [end,ec] = std::from_chars(v.data(),v.data()+v.size(),value);
        if (ec!=std::errc{} || end!=v.data()+v.size()) throw std::runtime_error("Bad station coordinate");
        return value;
    };
    if (csv.starts_with("\xef\xbb\xbf")) csv.remove_prefix(3);
    if (!csv.starts_with("\"STATION_NUMBER\",\"STATION_NAME\",\"SYMBOLOGY\",\"LATITUDE\",\"LONGITUDE\""))
        throw std::runtime_error("Unexpected Canadian station header");
    auto row = csv.find('\n');
    while (row != csv.npos) {
        csv.remove_prefix(row+1);
        row = csv.find('\n');
        auto line = csv.substr(0,row);
        if (line.empty()) continue;
        std::array<std::string,5> fields;
        for (auto& field : fields) {
            if (!line.starts_with('"')) throw std::runtime_error("Malformed Canadian station");
            line.remove_prefix(1);
            for (;;) {
                auto end = line.find('"');
                if (end==line.npos) throw std::runtime_error("Short Canadian station row");
                field += line.substr(0,end);
                line.remove_prefix(end+1);
                if (!line.starts_with('"')) break;
                field += '"';
                line.remove_prefix(1);
            }
            if (!line.starts_with(',')) throw std::runtime_error("Incomplete Canadian station");
            line.remove_prefix(1);
        }
        Station s{};
        s.id = fields[0];
        s.name = fields[1];
        s.position = {number(fields[4]),number(fields[3])};
        s.provider = Provider::canada;
        out.push_back(std::move(s));
    }
    return out;
}

unsigned prepareCanada(const std::filesystem::path& cache, std::stop_token stop) {
    CacheLock lock(cache / "hydro/prepare.lock",stop);
    StagedFile file(cache / "hydro/stations.csv");
    fetchHttps("https://api-proxy.edh-cde.dfo-mpo.gc.ca/catalogue/records/"
        "87b08750-4180-4d31-9414-a9470eba9b42/attachments/tide%20and%20water%20level%20station.csv",
        file.path(), 8<<20, stop, 45);
    auto bytes = readWholeFile(file.path(),8<<20);
    auto stations = canadianStations({reinterpret_cast<const char*>(bytes.data()),bytes.size()});
    ingest(cache,Product::tide,stations);
    return unsigned(stations.size());
}
}
