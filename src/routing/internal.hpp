#pragma once
#include <bbn/chart/engine.hpp>

namespace bbn::chart::routing {
Result<void> prepareGeometry(Observations &, const StorageOptions &, std::stop_token);
bool superseded(const Source &, std::span<const Source>);
bool excludedCoverage(const Feature &);
double radius(const RoutingProfile &);
bool valid(const RoutingProfile &);
std::vector<OverviewReplacement> selectDetail(Observations &, std::span<const GeoPosition>, double,
                                              const RoutingProfile &, const PassageConditions *, std::stop_token);
std::optional<RouteIssue> exclusion(const Feature &, const RoutingProfile &, const PassageConditions * = nullptr);
RoutingResult validate(Queries &, const std::vector<GeoPosition> &, const RoutingProfile &, std::stop_token,
                       const RoutingRequest * = nullptr, bool endpoint = false, const StorageOptions *cache = nullptr);
} // namespace bbn::chart::routing
