#include <chart_api/chart/routing.hpp>
#include "platform/files.hpp"
#include <charconv>
#include <cmath>
#include <format>
#include <libxml/parser.h>
#include <stdexcept>

namespace chart_api::chart {
namespace {
constexpr std::size_t maxGpxBytes = 8U << 20;
Result<GpxDocument> parseGpx(std::string_view bytes, bool geometryOnly) {
    Error invalid{ErrorCode::invalidArgument, "Invalid GPX"};
    if (bytes.empty() || bytes.size() > maxGpxBytes)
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
        if (!geometryOnly) {
            p.name = label(n, "name");
            p.symbol = label(n, "sym");
        }
        if (!coordinate(n, "lat", p.position.latitude) || !coordinate(n, "lon", p.position.longitude) ||
            !(std::abs(p.position.latitude) <= 90 && std::abs(p.position.longitude) <= 180) || p.name.size() > 256 ||
            p.symbol.size() > 256)
            return false;
        points.push_back(std::move(p));
        return true;
    };
    bool found = false;
    for (auto r = xmlFirstElementChild(root); r; r = xmlNextElementSibling(r)) {
        if (!geometryOnly && xmlStrEqual(r->name, BAD_CAST "wpt") && !read(r, result.marks))
            return invalid;
        if (!xmlStrEqual(r->name, BAD_CAST "rte"))
            continue;
        if (found)
            return invalid;
        found = true;
        if (!geometryOnly) {
            result.route.name = label(r, "name");
            result.routeDescription = label(r, "desc");
            if (result.route.name.size() > 256)
                return invalid;
        }
        for (auto n = xmlFirstElementChild(r); n; n = xmlNextElementSibling(n))
            if (xmlStrEqual(n->name, BAD_CAST "rtept") &&
                (result.route.points.size() >= 2048 || !read(n, result.route.points)))
                return invalid;
    }
    if (!found && result.marks.empty())
        return invalid;
    return result;
}
} // namespace
Result<GpxDocument> readGpx(std::string_view bytes) {
    return parseGpx(bytes, false);
}
Result<std::vector<GeoPosition>> readRouteGpx(std::string_view bytes) {
    auto doc = parseGpx(bytes, true);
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
    if (value.find('\0') != std::string::npos)
        throw std::invalid_argument("Invalid GPX");
    std::unique_ptr<xmlChar, xmlFreeFunc> escaped(xmlEncodeSpecialChars(nullptr, BAD_CAST value.c_str()), xmlFree);
    if (!escaped)
        throw std::bad_alloc();
    return std::format("<{}>{}</{}>", tag, reinterpret_cast<const char *>(escaped.get()), tag);
}
constexpr auto header = R"(<gpx xmlns="http://www.topografix.com/GPX/1/1" version="1.1" creator="BBN Chartplotter">)";
} // namespace
std::string writeGpx(const GpxDocument &doc) {
    if (doc.route.points.size() > 2048 || doc.route.name.size() > 256)
        throw std::invalid_argument("Invalid GPX");
    std::string xml = header;
    auto point = [&](const RoutePoint &p, std::string_view tag) {
        if (p.name.size() > 256 || p.symbol.size() > 256)
            throw std::invalid_argument("Invalid GPX");
        xml += std::format(R"(<{} lat="{}" lon="{}">{}{}</{}>)", tag, decimal(p.position.latitude),
                           decimal(p.position.longitude), element("name", p.name), element("sym", p.symbol), tag);
        if (xml.size() > maxGpxBytes)
            throw std::length_error("Invalid GPX");
    };
    for (auto &p : doc.marks)
        point(p, "wpt");
    if (!doc.route.points.empty() || !doc.route.name.empty()) {
        xml += "<rte>" + element("name", doc.route.name) + element("desc", doc.routeDescription);
        for (auto &p : doc.route.points)
            point(p, "rtept");
        xml += "</rte>";
    }
    xml += "</gpx>";
    if (xml.size() > maxGpxBytes)
        throw std::length_error("Invalid GPX");
    return xml;
}
Result<void> exportGpx(const std::filesystem::path &path, const GpxDocument &doc) try {
    auto xml = writeGpx(doc);
    if (!readGpx(xml))
        return Error{ErrorCode::invalidArgument, "Invalid GPX"};
    auto error = ::chart::platform::writeNewFile(path, xml);
    if (error)
        return Error{ErrorCode::unavailable, error == std::errc::file_exists ? "Choose another name" : "Failed"};
    return {};
} catch (const std::exception &) {
    return Error{ErrorCode::invalidArgument, "Invalid GPX"};
}
std::string gpxPassageNotes(const RouteCandidate &route) {
    std::string text;
    auto line = [&](const std::string &s) {
        if (!text.empty())
            text += '\n';
        text += s;
        if (text.size() > maxGpxBytes)
            throw std::length_error("Invalid GPX");
    };
    for (const auto &leg : route.legs)
        if (leg.waitAfterArrival) {
            line("Requires a scheduled stop. GPX omits holding and environmental constraints. Revalidate before use.");
            break;
        }
    if (route.waypoints.size() > 2 && route.vessel.minimumTurningRadiusMeters > 0)
        line("Requires independent swept-path validation. Minimum turn radius " +
             decimal(route.vessel.minimumTurningRadiusMeters) + " m. Waypoints are not the vessel track.");
    if (!route.advisories.empty()) {
        line("Chart cautions for planning. Recheck charts, restrictions and conditions before use.");
        for (const auto &a : route.advisories) {
            // The reported leg locates the first encounter, not the extent of a rule.
            std::string entry;
            if (a.leg)
                entry = std::format("Leg {} · ", *a.leg + 1);
            if (a.chart && !a.chart->cell.empty())
                entry += a.chart->cell + " · ";
            if (!a.name.empty())
                entry += a.name + " · ";
            entry += a.reason;
            if (!a.note.empty())
                entry += " · " + a.note;
            line(entry);
        }
    }
    return text;
}
std::string writeRouteGpx(const RouteCandidate &route) {
    GpxDocument doc;
    doc.routeDescription = gpxPassageNotes(route);
    for (auto p : route.waypoints)
        doc.route.points.push_back({p});
    return writeGpx(doc);
}
} // namespace chart_api::chart
