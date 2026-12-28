#include <bbn/chart/routing.hpp>
#include <charconv>
#include <cmath>
#include <format>
#include <libxml/parser.h>
#include <stdexcept>

namespace bbn::chart {
Result<GpxDocument> readGpx(std::string_view bytes) {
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
    GpxDocument result;
    auto coordinate = [](xmlNodePtr n, const char *key, double &value) {
        std::unique_ptr<xmlChar, xmlFreeFunc> s(xmlGetProp(n, BAD_CAST key), xmlFree);
        if (!s)
            return false;
        auto begin = reinterpret_cast<const char *>(s.get());
        auto end = begin + xmlStrlen(s.get());
        auto r = std::from_chars(begin, end, value);
        return r.ec == std::errc{} && r.ptr == end;
    };
    auto label = [](xmlNodePtr parent, const char *tag) {
        for (auto n = xmlFirstElementChild(parent); n; n = xmlNextElementSibling(n))
            if (xmlStrEqual(n->name, BAD_CAST tag)) {
                std::unique_ptr<xmlChar, xmlFreeFunc> text(xmlNodeGetContent(n), xmlFree);
                if (text)
                    return std::string(reinterpret_cast<const char *>(text.get()));
            }
        return std::string{};
    };
    auto read = [&](xmlNodePtr n, std::vector<RoutePoint> &points) {
        RoutePoint p{};
        p.name = label(n, "name");
        p.symbol = label(n, "sym");
        if (!coordinate(n, "lat", p.position.latitude) || !coordinate(n, "lon", p.position.longitude) ||
            !(std::abs(p.position.latitude) <= 90 && std::abs(p.position.longitude) <= 180) || p.name.size() > 256 ||
            p.symbol.size() > 256 || points.size() == 2048)
            return false;
        points.push_back(std::move(p));
        return true;
    };
    bool found = false;
    for (auto r = xmlFirstElementChild(root); r; r = xmlNextElementSibling(r)) {
        if (xmlStrEqual(r->name, BAD_CAST "wpt") && !read(r, result.marks))
            return invalid;
        if (!xmlStrEqual(r->name, BAD_CAST "rte"))
            continue;
        if (found)
            return invalid;
        found = true;
        result.route.name = label(r, "name");
        for (auto n = xmlFirstElementChild(r); n; n = xmlNextElementSibling(n))
            if (xmlStrEqual(n->name, BAD_CAST "rtept") && !read(n, result.route.points))
                return invalid;
    }
    if (!found && result.marks.empty())
        return invalid;
    return result;
}
Result<std::vector<GeoPosition>> readRouteGpx(std::string_view bytes) {
    auto doc = readGpx(bytes);
    if (!doc)
        return doc.error();
    std::vector<GeoPosition> points;
    for (auto &p : doc.value().route.points)
        points.push_back(p.position);
    if (points.size() < 2)
        return Error{ErrorCode::invalidArgument, "Expected at least two route points"};
    return points;
}
namespace {
// The shortest round-tripping decimal without exponent notation (xsd:decimal).
std::string decimal(double value) {
    char buffer[768];
    auto [end, error] = std::to_chars(buffer, buffer + sizeof buffer, value, std::chars_format::fixed);
    if (error != std::errc{})
        throw std::runtime_error("Cannot format GPX coordinate");
    return std::string(buffer, end);
}
std::string element(std::string_view tag, const std::string &value) {
    if (value.empty())
        return {};
    std::unique_ptr<xmlChar, xmlFreeFunc> escaped(xmlEncodeSpecialChars(nullptr, BAD_CAST value.c_str()), xmlFree);
    if (!escaped)
        throw std::bad_alloc();
    return std::format("<{}>{}</{}>", tag, reinterpret_cast<const char *>(escaped.get()), tag);
}
constexpr auto header = R"(<gpx xmlns="http://www.topografix.com/GPX/1/1" version="1.1" creator="BBN Chartplotter">)";
} // namespace
std::string writeGpx(const GpxDocument &doc) {
    std::string xml = header;
    auto point = [&](const RoutePoint &p, std::string_view tag) {
        xml += std::format(R"(<{} lat="{}" lon="{}">{}{}</{}>)", tag, decimal(p.position.latitude),
                           decimal(p.position.longitude), element("name", p.name), element("sym", p.symbol), tag);
    };
    for (auto &p : doc.marks)
        point(p, "wpt");
    if (!doc.route.points.empty()) {
        xml += "<rte>" + element("name", doc.route.name);
        for (auto &p : doc.route.points)
            point(p, "rtept");
        xml += "</rte>";
    }
    return xml + "</gpx>";
}
std::string writeRouteGpx(const RouteCandidate &route) {
    std::string xml = std::string(header) + "<rte>";
    bool scheduledWait = false;
    for (const auto &leg : route.legs)
        scheduledWait |= leg.waitAfterArrival.has_value();
    if (scheduledWait)
        xml += "<desc>Requires a scheduled stop. GPX omits holding and environmental constraints. Revalidate before "
               "use.</desc>";
    else if (route.waypoints.size() > 2 && route.vessel.minimumTurningRadiusMeters > 0)
        xml += "<desc>Requires independent swept-path validation. Minimum turn radius " +
               decimal(route.vessel.minimumTurningRadiusMeters) + " m. Waypoints are not the vessel track.</desc>";
    for (auto p : route.waypoints)
        xml += std::format(R"(<rtept lat="{}" lon="{}"/>)", decimal(p.latitude), decimal(p.longitude));
    return xml + "</rte></gpx>";
}
} // namespace bbn::chart
