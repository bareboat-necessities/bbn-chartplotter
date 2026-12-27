#pragma once
#include <bbn/chart/engine.hpp>

namespace bbn::chart::routing {
Result<void> prepareGeometry(Observations&, const StorageOptions&, std::stop_token);
double radius(const RoutingProfile &);
bool valid(const RoutingProfile &);
std::optional<RouteIssue> exclusion(const Feature &, const RoutingProfile &);
RoutingResult validate(Queries &, const std::vector<GeoPosition> &, const RoutingProfile &, std::stop_token);
} // namespace bbn::chart::routing
