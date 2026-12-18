#include "hydro/norway.hpp"
#include "cache/cache_file.hpp"
#include "downloader/http_fetch.hpp"
#include <libxml/parser.h>
#include <charconv>
#include <format>
#include <thread>

namespace chart::hydro {
using namespace std::chrono;
namespace {
using Document = std::unique_ptr<xmlDoc,decltype(&xmlFreeDoc)>;
bool named(xmlNode* node, const char* name) {
    return node && node->type==XML_ELEMENT_NODE && xmlStrEqual(node->name,BAD_CAST name);
}
Document parse(std::string_view xml) {
    if (xml.size()>2*1024*1024 || xml.find("<!DOCTYPE")!=xml.npos)
        throw std::runtime_error("Invalid Kartverket XML");
    Document doc(xmlReadMemory(xml.data(),int(xml.size()),nullptr,nullptr,XML_PARSE_NONET),xmlFreeDoc);
    if (!doc || doc->intSubset || doc->extSubset || !named(xmlDocGetRootElement(doc.get()),"tide"))
        throw std::runtime_error("Unexpected Kartverket document");
    return doc;
}
std::string field(xmlNode* node, const char* key) {
    std::unique_ptr<xmlChar,xmlFreeFunc> s(xmlGetProp(node,BAD_CAST key),xmlFree);
    if (!s) throw std::runtime_error("Missing Kartverket field");
    return reinterpret_cast<const char*>(s.get());
}
double number(const std::string& s) {
    double v{};
    auto [ptr,ec] = std::from_chars(s.data(),s.data()+s.size(),v);
    if (ec!=std::errc{} || ptr!=s.data()+s.size() || !std::isfinite(v))
        throw std::runtime_error("Invalid Kartverket value");
    return v;
}
Time utc(std::string_view s) {
    int y,m,d,h,mm;
    if (s.size()!=25 || !s.ends_with(":00+00:00") ||
        std::sscanf(std::string(s).c_str(),"%4d-%2d-%2dT%2d:%2d",&y,&m,&d,&h,&mm)!=5 ||
        h<0 || h>=24 || mm<0 || mm>=60) throw std::runtime_error("Expected UTC station time");
    const year_month_day date{year(y),month(unsigned(m)),day(unsigned(d))};
    if (!date.ok()) throw std::runtime_error("Invalid station date");
    return sys_days(date)+hours(h)+minutes(mm);
}
}
std::vector<Station> norwegianStations(std::string_view xml) {
    auto doc = parse(xml);
    std::vector<Station> result;
    for (auto group=xmlDocGetRootElement(doc.get())->children;group;group=group->next) {
        if (!named(group,"stationinfo")) continue;
        for (auto node=group->children;node;node=node->next) {
            if (!named(node,"location") || field(node,"type")!="PERM") continue;
            Station s{};
            s.provider=Provider::norway;
            s.name=field(node,"name");
            s.id=field(node,"code");
            s.position={number(field(node,"longitude")),number(field(node,"latitude"))};
            if (s.id.size()!=3 || s.id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ")!=s.id.npos ||
                !(std::abs(s.position.latitude)<=90 && std::abs(s.position.longitude)<=180))
                throw std::runtime_error("Invalid Kartverket station");
            result.push_back(std::move(s));
        }
    }
    if (result.empty()) throw std::runtime_error("No Norwegian gauges");
    return result;
}
std::vector<Sample> norwegianLevels(std::string_view xml, std::string_view id) {
    auto doc=parse(xml);
    std::vector<Sample> result;
    for (auto group=xmlDocGetRootElement(doc.get())->children;group;group=group->next) {
        if (!named(group,"stationdata")) continue;
        for (auto site=group->children;site;site=site->next) {
            if (!named(site,"location") || field(site,"code")!=id) continue;
            for (auto data=site->children;data;data=data->next) {
                if (!named(data,"data") || field(data,"type")!="prediction" ||
                    field(data,"unit")!="cm" || field(data,"reflevelcode")!="CD") continue;
                for (auto node=data->children;node;node=node->next) {
                    if (!named(node,"waterlevel")) continue;
                    if (field(node,"flag")!="pre") throw std::runtime_error("Unexpected prediction flag");
                    auto time=utc(field(node,"time"));
                    double height=number(field(node,"value"))/100;
                    if (std::abs(height)>30 || (!result.empty() && time-result.back().utc!=10min))
                        throw std::runtime_error("Invalid Kartverket series");
                    result.push_back({time,float(height)});
                }
            }
        }
    }
    if (result.size()<2) throw std::runtime_error("Missing CD predictions");
    return result;
}

std::string kartverket(const std::filesystem::path& dir, const Station* s, Time start,
                       unsigned window, std::stop_token stop) {
    std::string url="https://vannstand.kartverket.no/tideapi.php?lang=en&tide_request=";
    if (!s) url+="stationlist";
    else url+=std::format("stationdata&stationcode={}&refcode=cd&datatype=pre&interval=10&dst=0&tzone=0"
        "&fromtime={:%F}T00%3A00&totime={:%F}T00%3A00",s->id,start,start+days(window+1));
    StagedFile file(dir/"station.xml");
    for (unsigned attempt=0;;++attempt) {
        try {
            fetchHttps(url,file.path(),2<<20,stop,30);
            break;
        } catch (const RetryableDownloadError&) {
            if (attempt || stop.stop_requested()) throw;
            std::this_thread::sleep_for(1s);
        }
    }
    auto bytes=readWholeFile(file.path(),2<<20);
    return {reinterpret_cast<const char*>(bytes.data()),bytes.size()};
}
}
