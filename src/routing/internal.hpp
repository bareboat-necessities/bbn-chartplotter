#pragma once
#include <chart_api/chart/engine.hpp>
#include <map>
#include <array>

namespace chart { class FeatureStore; }
namespace chart_api::chart::routing {
using Stores = std::vector<std::shared_ptr<::chart::FeatureStore>>;
Result<Stores> planningStores(Queries &, RoutingDataPolicy);
bool regionalRequest(const RoutingRequest &);
std::optional<RoutingResult> gridRoute(Queries &, const RoutingRequest &, RoutingStatistics &, std::stop_token,
                                       std::vector<GeoPosition> *sketch = nullptr);
std::span<const std::filesystem::path> observedPacks(const Observations &);
using Mesh = std::vector<std::array<GeoPosition, 3>>;
Result<void> prepareGeometry(Observations &, const StorageOptions &, std::stop_token, Mesh * = nullptr);
// A cell that excludes the whole query can still supersede an older edition.
class Generations {
public:
    explicit Generations(const Observations &);
    bool superseded(const Source &) const;

private:
    std::map<std::pair<std::string, std::string>, std::pair<unsigned, std::optional<unsigned>>> latest;
};
bool excludedCoverage(const Feature &);
double radius(const RoutingProfile &);
// Lateral reserve on each side of the hull, including permitted cross-track error.
double lateralAllowance(const RoutingProfile &);
bool valid(const RoutingProfile &);
std::vector<OverviewReplacement> selectDetail(Observations &, std::span<const GeoPosition>, double,
                                              const RoutingProfile &, const PassageConditions *, std::stop_token);
// The charts and features between which an explicit survey referral can transfer responsibility.
bool overviewChart(const Source &);
bool detailedChart(const Source &);
bool refersToDetail(const Feature &);
bool yieldsToDetail(const Feature &, const Source &overview, const RoutingProfile &, const PassageConditions *);
std::optional<RouteIssue> exclusion(const Feature &, const RoutingProfile &, const PassageConditions * = nullptr);
RoutingResult validate(Queries &, const std::vector<GeoPosition> &, const RoutingProfile &, std::stop_token,
                       const RoutingRequest * = nullptr, bool endpoint = false, const StorageOptions *cache = nullptr,
                       bool allHeadings = false);
} // namespace chart_api::chart::routing
