#include <bbn/chart/routing.hpp>
#include <libxml/parser.h>
#include <charconv>
#include <cmath>
#include <format>
#include <stdexcept>

namespace bbn::chart {
Result<std::vector<GeoPosition>> readRouteGpx(std::string_view bytes) {
    Error invalid{ErrorCode::invalidArgument, "Expected one GPX route with 2 to 2048 valid route points"};
    if (bytes.empty() || bytes.size() > (8U << 20))
        return invalid;
    std::unique_ptr<xmlDoc, decltype(&xmlFreeDoc)> doc(
        xmlReadMemory(bytes.data(), static_cast<int>(bytes.size()), nullptr, nullptr, XML_PARSE_NONET), xmlFreeDoc);
    if (!doc || doc->intSubset || doc->extSubset)
        return invalid;
    auto root = xmlDocGetRootElement(doc.get());
    if (!root || !xmlStrEqual(root->name, BAD_CAST "gpx"))
        return invalid;
    std::vector<GeoPosition> points;
    auto coordinate = [](xmlNodePtr n, const char *key, double &value) {
        std::unique_ptr<xmlChar, xmlFreeFunc> s(xmlGetProp(n, BAD_CAST key), xmlFree);
        if (!s)
            return false;
        auto begin = reinterpret_cast<const char *>(s.get());
        auto end = begin + xmlStrlen(s.get());
        auto r = std::from_chars(begin, end, value);
        return r.ec == std::errc{} && r.ptr == end;
    };
    bool found = false;
    for (auto r = xmlFirstElementChild(root); r; r = xmlNextElementSibling(r)) {
        if (!xmlStrEqual(r->name, BAD_CAST "rte"))
            continue;
        if (found)
            return invalid;
        found = true;
        for (auto n = xmlFirstElementChild(r); n; n = xmlNextElementSibling(n)) {
            if (!xmlStrEqual(n->name, BAD_CAST "rtept"))
                continue;
            GeoPosition p;
            if (!coordinate(n, "lat", p.latitude) || !coordinate(n, "lon", p.longitude) ||
                !(std::abs(p.latitude) <= 90 && std::abs(p.longitude) <= 180) || points.size() == 2048)
                return invalid;
            points.push_back(p);
        }
    }
    if (points.size() < 2)
        return invalid;
    return points;
}
std::string writeRouteGpx(const RouteCandidate &route) {
    std::string xml =
        R"(<gpx xmlns="http://www.topografix.com/GPX/1/1" version="1.1" creator="BBN Chartplotter"><rte>)";
    // The shortest round-tripping decimal without exponent notation (xsd:decimal).
    auto decimal = [](double value) {
        char buffer[768];
        auto [end, error] = std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed);
        if (error != std::errc{}) throw std::runtime_error("Cannot format GPX coordinate");
        return std::string(buffer, end);
    };
    bool scheduledWait = false;
    for (const auto &leg : route.legs)
        scheduledWait |= leg.waitAfterArrival.has_value();
    if (scheduledWait)
        xml += "<desc>Requires a scheduled stop. GPX omits holding and environmental constraints. Revalidate before use.</desc>";
    else if (route.waypoints.size() > 2 && route.vessel.minimumTurningRadiusMeters > 0)
        xml += "<desc>Requires independent swept-path validation. Minimum turn radius " +
               decimal(route.vessel.minimumTurningRadiusMeters) + " m. Waypoints are not the vessel track.</desc>";
    for (auto p : route.waypoints)
        xml += std::format(R"(<rtept lat="{}" lon="{}"/>)", decimal(p.latitude), decimal(p.longitude));
    return xml + "</rte></gpx>";
}
} // namespace bbn::chart
