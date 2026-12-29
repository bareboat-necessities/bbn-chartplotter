#pragma once
#include <chart_api/chart/engine.hpp>
#include <map>
#include <array>
#include <set>

namespace chart {
class CorridorSections;
class FeatureStore;
}
namespace chart_api::chart::routing {
using Stores = std::vector<std::shared_ptr<::chart::FeatureStore>>;
Result<Stores> planningStores(Queries &, RoutingDataPolicy);
// Charted areas, structures and dangers, from stores that stay open. They come
// without resolved metadata and coverage, so they can only guide a proposal.
class Outlines {
public:
    static Result<Outlines> open(Queries &, RoutingDataPolicy);
    // Calls the visitor from several threads, and only once for each feature
    // in the lifetime of this object.
    Result<void> visit(const GeoBounds &, const std::function<void(const Feature &)> &, std::stop_token);

private:
    Stores stores;
    std::set<std::pair<const ::chart::FeatureStore *, std::int64_t>> seen;
};
bool regionalRequest(const RoutingRequest &);
struct ChartTrack {
    std::vector<GeoPosition> points;
    bool disconnected{};
};
ChartTrack recommendedTrack(Queries &, const RoutingRequest &, std::stop_token);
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
// On a straight leg, with the bow ahead.
double straightRadius(const RoutingProfile &);
// Lateral reserve on each side of the hull, including permitted cross-track error.
double lateralAllowance(const RoutingProfile &);
bool valid(const RoutingProfile &);
// Attributes of the source chart take precedence over the normalized ones.
const std::string *attribute(const Feature &, std::string_view);
std::optional<double> number(const Feature &, std::string_view);
bool type(const Feature &, std::initializer_list<std::string_view>);
std::optional<double> metres(const DepthEvidence &);
bool depthContour(const Feature &);

// The best scale rule. Where a larger scale chart of the same producer has
// a depth area with an assessed survey, it decides over land, depth areas and
// other generalized features of a smaller scale chart.
bool scaledChart(const Source &);
bool overviewChart(const Source &);
bool decidesOver(const Source &detail, const Source &overview);
bool generalized(const Feature &);
bool assessedSurvey(const Feature &);
bool chartedDepthArea(const Feature &, const Source &);
bool provisionalWater(const Feature &, const RoutingProfile &, const PassageConditions *);
bool samePassage(const Feature &overview, const Feature &detail);
// Remove adverse features that a larger scale chart replaces throughout the corridor.
std::vector<OverviewReplacement> applyDetail(Observations &, ::chart::CorridorSections &, const RoutingProfile &,
                                             const PassageConditions *, std::stop_token,
                                             std::vector<Feature> *retainedRules = nullptr);

// A charted regulation. The status is validatedCandidate if the navigator has
// to read it but it does not close the water.
std::optional<RouteIssue> chartedRule(const Feature &, bool omissionResolved = false);
// False if the list has this rule already.
bool addAdvisory(std::vector<RouteIssue> &, RouteIssue);
// Keep a proposal out of the area if that costs little.
bool avoidable(const Feature &);
std::string chartedName(const Feature &);
std::string chartedNote(const Feature &);
// No status, period, text file or note that puts the charted clearance in doubt.
bool settledStructure(const Feature &);
// A fixed span charted as a polygon between its supports.
bool chartedSpan(const Feature &);
bool fixedBridge(const Feature &);
// Whether another opening of the same bridge is higher and as wide.
bool hasHigherSpan(const Feature &deck, std::span<const Feature *const> spans);
// Lowest height that the note on the structure leaves of the charted one.
std::optional<double> notedHeight(const Feature &, double charted);
// The part of a span outside its charted opening, as WKB. Empty if none.
std::optional<std::vector<std::uint8_t>> closedDeck(const Feature &, std::span<const Feature *const> fairways);
bool deckFairway(const Feature &);
// A rough course through the charted water between two positions. The region
// extends beyond them by the margin in metres. No course means that the region
// cannot be drawn, and an empty one that there is no way through. It says where
// to search and never replaces a survey.
std::optional<std::vector<GeoPosition>> roughCourse(Queries &, const RoutingRequest &, double margin, std::stop_token);
std::optional<RouteIssue> exclusion(const Feature &, const RoutingProfile &, const PassageConditions * = nullptr);
// Why a check has rejected a route, and where. Without a feature the charts have
// no continuous depths there.
struct Conflict {
    std::optional<Feature> feature;
    std::optional<GeoPosition> position;
};
RoutingResult validate(Queries &, const std::vector<GeoPosition> &, const RoutingProfile &, std::stop_token,
                       const RoutingRequest * = nullptr, bool endpoint = false, const StorageOptions *cache = nullptr,
                       bool allHeadings = false, std::vector<Conflict> *conflicts = nullptr);
} // namespace chart_api::chart::routing
