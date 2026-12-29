#include "internal.hpp"
#include "charts/navigation_queries.hpp"
#include "enc/s101_vocabulary.hpp"
#include <ogr_geometry.h>
#include <algorithm>
#include <bitset>
#include <cctype>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <ranges>

namespace chart_api::chart::routing {
using enum RouteStatus;

std::optional<double> number(const Feature &f, std::string_view key) {
    const auto text = attribute(f, key);
    if (!text)
        return {};
    double v{};
    auto last = text->data() + text->size();
    auto r = std::from_chars(text->data(), last, v);
    return r.ec == std::errc{} && r.ptr == last && std::isfinite(v) ? std::optional{v} : std::nullopt;
}
const std::string *attribute(const Feature &f, std::string_view key) {
    for (const auto *attributes : {&f.sourceAttributes, &f.attributes})
        for (const auto &a : *attributes)
            if (a.name == key)
                return &a.value;
    return nullptr;
}
bool type(const Feature &f, std::initializer_list<std::string_view> names) {
    return std::ranges::any_of(names, [&](auto n) { return f.id.type == n || f.objectClass == n; });
}
std::optional<double> metres(const DepthEvidence &d) {
    if (d.uncertain || !d.value || !std::isfinite(*d.value) || d.datum.empty())
        return {};
    return ::chart::chartMetres(*d.value, d.units);
}

bool depthContour(const Feature &f) { return type(f, {"DEPCNT", "DepthContour"}); }

namespace {
std::optional<unsigned> versionNumber(const std::string &text) {
    unsigned v{};
    auto end = text.data() + text.size();
    auto read = std::from_chars(text.data(), end, v);
    if (read.ec != std::errc{} || read.ptr != end)
        return {};
    return v;
}
std::string lowercase(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return text;
}
// Figures in metres within a charted note, e.g. "33.5 meters/110 feet".
// The heights in a note, in metres. "2.1 meters/7 feet" is one height.
std::vector<double> heightsIn(std::string_view text) {
    std::vector<double> values;
    size_t last = 0;
    bool metric{};
    for (size_t i = 0; i < text.size(); ++i) {
        const auto digit = [&](size_t at) { return at < text.size() && std::isdigit(static_cast<unsigned char>(text[at])); };
        if (!digit(i) || (i && (digit(i - 1) || text[i - 1] == '.')))
            continue;
        double v{};
        const auto read = std::from_chars(text.data() + i, text.data() + text.size(), v);
        const auto begin = std::min(text.size(), text.find_first_not_of(' ', read.ptr - text.data()));
        auto end = begin;
        while (end < text.size() && std::isalpha(static_cast<unsigned char>(text[end])))
            ++end;
        const auto unit = text.substr(begin, end - begin);
        const bool metres = unit == "m" || unit.starts_with("met"), feet = unit == "ft" || unit == "feet" || unit == "foot";
        if (read.ec != std::errc{} || !(metres || feet))
            continue;
        const bool pair = !values.empty() && metres != metric && text.substr(last, i - last).find_first_not_of(" /()") == text.npos;
        if (!pair)
            values.push_back(metres ? v : v * .3048);
        else if (metres)
            values.back() = v;
        metric = metres;
        last = end;
    }
    return values;
}
} // namespace

Generations::Generations(const Observations &data) {
    auto observe = [&](const Source &s) {
        if (s.producer.empty() || s.cell.empty())
            return;
        if (auto edition = versionNumber(s.edition)) {
            auto &current = latest[{s.producer, s.cell}];
            current = std::max(current, std::pair{*edition, versionNumber(s.update)});
        }
    };
    for (const auto &s : data.coverageSources)
        observe(s);
    for (const auto &f : data.features)
        observe(f.chart);
}

bool Generations::superseded(const Source &s) const {
    auto it = latest.find({s.producer, s.cell});
    auto edition = versionNumber(s.edition);
    if (it == latest.end() || !edition)
        return false;
    auto [next, revision] = it->second;
    auto update = versionNumber(s.update);
    return next > *edition || (next == *edition && update && revision && *revision > *update);
}

bool excludedCoverage(const Feature &f) { return number(f, "CATCOV") == 2 || number(f, "categoryOfCoverage") == 2; }

// NOAA compiles its ENC cells in scale bands over the same water. Other
// producers are left out until their scales and datums have been checked.
bool scaledChart(const Source &s) {
    return s.producer == "550" && s.cell.starts_with("US") && s.cell.size() == 8 &&
           s.source == "noaa/" + s.cell + ".zip" && !s.fingerprint.empty() && versionNumber(s.edition) &&
           versionNumber(s.update) && (s.datum == "12" || s.datum == "25") && s.units == "m" && s.scale > 0;
}
bool overviewChart(const Source &s) { return scaledChart(s) && s.scale >= 350000; }
bool decidesOver(const Source &detail, const Source &overview) {
    return scaledChart(detail) && scaledChart(overview) && detail.scale < overview.scale &&
           detail.cell != overview.cell && detail.datum == overview.datum;
}
// NOAA marks parts of a chart that leave out soundings and dangers. What the
// chart shows there cannot carry a route. A more detailed chart still can.
static bool omitsDetail(const Feature &f) {
    if (!type(f, {"CTNARE", "CautionArea"}))
        return false;
    for (auto key : {"INFORM", "information.text"})
        if (const auto *note = attribute(f, key)) {
            const auto text = lowercase(*note);
            if (text.find("not support safe navigation") != std::string::npos ||
                (text.find("omitted") != std::string::npos && text.find("bathymetry") != std::string::npos))
                return true;
        }
    return false;
}
// Compilation at a smaller scale moves, merges and omits these. Isolated
// dangers, soundings and restrictions are deliberate at every scale.
bool generalized(const Feature &f) {
    // The restricted-area query role also covers a plain CTNARE. Only its
    // warning about missing detail can be superseded, never a coded rule.
    if (omitsDetail(f)) {
        const auto remaining = chartedRule(f, true);
        return !f.modeled && !attribute(f, "CATREA") && remaining &&
               remaining->status == RouteStatus::validatedCandidate;
    }
    if (f.modeled || f.restricted)
        return false;
    const auto &t = f.id.type;
    return t == "LNDARE" || t == "COALNE" || t == "SLCONS" || t == "PONTON" || t == "DEPARE" || t == "DRGARE" ||
           t == "DEPCNT" || t == "M_QUAL" || t == "UNSARE" || f.overhead;
}
bool assessedSurvey(const Feature &f) {
    if (f.id.type != "M_QUAL")
        return false;
    const auto zone = number(f, "CATZOC");
    return zone && *zone >= 1 && *zone <= 4;
}
bool chartedDepthArea(const Feature &f, const Source &s) {
    if (f.modeled || (f.id.type != "DEPARE" && f.id.type != "DRGARE") || f.depths.size() != 1)
        return false;
    const auto &d = f.depths.front();
    return d.kind == DepthKind::area && d.datum == s.datum && metres(d);
}
// A search window can hold several surveys, and then the quality or the
// reference of a large depth area is not the same everywhere. Its charted
// depth can still guide a proposal. Validation resolves it along the track.
bool provisionalWater(const Feature &f, const RoutingProfile &p, const PassageConditions *water) {
    if (!type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"}) || f.modeled || f.depths.size() != 1)
        return false;
    auto assumed = f;
    auto &d = assumed.depths.front();
    if (d.kind != DepthKind::area || d.localOrigin || !d.value)
        return false;
    assumed.incomplete = d.uncertain = false;
    d.horizontalAccuracyMeters.reset();
    if (d.datum.empty())
        d.datum = f.chart.datum;
    if (d.units.empty())
        d.units = f.chart.units;
    return !exclusion(assumed, p, water);
}
// The overview puts a bridge or cable where its scale allows. The detailed
// chart must have one there as well before it can take over.
bool samePassage(const Feature &overview, const Feature &detail) {
    if (!detail.overhead || overview.id.type != detail.id.type)
        return false;
    const auto apart = ::chart::separation(overview.geometryWkb, detail.geometryWkb);
    return apart && *apart <= overview.chart.scale * .001;
}

std::vector<OverviewReplacement> applyDetail(Observations &data, ::chart::CorridorSections &corridor,
                                             const RoutingProfile &p, const PassageConditions *water,
                                             std::stop_token stop, std::vector<Feature> *retainedRules) {
    std::vector<OverviewReplacement> decisions;
    const auto &sources = data.coverageSources;
    if (sources.size() < 2)
        return decisions;
    const Generations generations(data);
    std::vector<::chart::ChartDetail> charts(sources.size());
    bool layered = false;
    for (size_t i = 0; i < sources.size(); ++i)
        for (size_t j = 0; j < sources.size(); ++j)
            if (decidesOver(sources[j], sources[i]) && !generations.superseded(sources[j])) {
                charts[i].finer.push_back(j);
                layered = true;
            }
    if (!layered)
        return decisions;
    std::vector<std::optional<size_t>> owner(data.features.size());
    for (size_t i = 0; i < data.features.size(); ++i) {
        const auto &f = data.features[i];
        for (size_t j = 0; j < sources.size(); ++j)
            if (sources[j].source == f.id.source && sources[j].member == f.id.member &&
                sources[j].fingerprint == f.id.fingerprint)
                owner[i] = j;
        if (!owner[i] || f.modeled)
            continue;
        auto &chart = charts[*owner[i]];
        if (f.id.type == "M_COVR")
            (number(f, "CATCOV") == 1 ? chart.evidence.coverage : chart.evidence.exclusions).push_back(f.geometryWkb);
        else if (assessedSurvey(f))
            chart.quality.push_back(f.geometryWkb);
        else if (chartedDepthArea(f, sources[*owner[i]]))
            chart.evidence.depths.push_back(f.geometryWkb);
    }
    corridor.setDetail(charts);
    std::vector<bool> replaced(data.features.size());
    for (size_t i = 0; i < data.features.size() && !stop.stop_requested(); ++i) {
        const auto &f = data.features[i];
        // The opening of a bridge is located later, so any bridge can count.
        if (!owner[i] || charts[*owner[i]].finer.empty() || !generalized(f) || !(f.overhead || exclusion(f, p, water)))
            continue;
        const auto &finer = charts[*owner[i]].finer;
        if (f.overhead && std::ranges::none_of(finer, [&](size_t j) {
                return std::ranges::any_of(std::views::iota(size_t{}, data.features.size()), [&](size_t k) {
                    return owner[k] == j && samePassage(f, data.features[k]);
                });
            }))
            continue;
        const auto detail = corridor.replacedBy(*owner[i], f.geometryWkb);
        replaced[i] = !detail.empty();
        // The larger survey only answers the coverage question. A rule
        // sharing the same feature still applies at the original location.
        if (replaced[i] && retainedRules && omitsDetail(f) && (attribute(f, "RESTRN") || attribute(f, "restriction")))
            retainedRules->push_back(f);
        for (auto j : detail) {
            auto known = std::ranges::find(decisions, sources[j].fingerprint,
                                           [](const auto &d) { return d.detailedChart.fingerprint; });
            if (known == decisions.end())
                known = decisions.insert(known, OverviewReplacement{sources[j], {}});
            known->features.push_back(f.id);
        }
    }
    corridor.setDetail({});
    size_t index = 0;
    std::erase_if(data.features, [&](const Feature &) { return replaced[index++]; });
    return decisions;
}

// RESTRN and its S-101 counterpart use the same list of codes.
namespace {
enum class Restriction { none, activity, entry, closed, unknown };
using RestrictionCodes = std::bitset<28>;
// No value if the list cannot be read.
std::optional<RestrictionCodes> restrictionCodes(const Feature &f) {
    if (attribute(f, "restrn") || attribute(f, "inlandRestrictionCode"))
        return {};
    RestrictionCodes codes;
    for (auto key : {"RESTRN", "restriction"}) {
        const auto *text = attribute(f, key);
        if (!text)
            continue;
        const char *at = text->data(), *end = at + text->size();
        do {
            int code{};
            const auto read = std::from_chars(at, end, code);
            if (read.ec != std::errc{} || (read.ptr != end && *read.ptr != ',') || code < 1 || code > 27)
                return {};
            codes.set(code);
            if (read.ptr == end)
                break;
            at = read.ptr + 1;
        } while (true);
    }
    return codes;
}
Restriction restriction(const Feature &f) {
    const auto codes = restrictionCodes(f);
    if (!codes)
        return Restriction::unknown;
    if (codes->test(7) || codes->test(14))
        return Restriction::closed;
    if (codes->test(8))
        return Restriction::entry;
    return codes->any() ? Restriction::activity : Restriction::none;
}
// Discharge, wake, stopping and speed. The others are about anchors, fishing
// and work on the seabed.
bool concernsPassage(const RestrictionCodes &codes) {
    return codes.test(13) || codes.test(16) || codes.test(17) || codes.test(25) || codes.test(27);
}
const char *activityRule(const RestrictionCodes &codes) {
    if (codes.count() == 1 && codes.test(16))
        return "No-discharge zone";
    if (codes.count() == 1 && codes.test(13))
        return "No-wake zone";
    return "Restricted activities in this area";
}
bool regulated(const Feature &f) {
    return type(f, {"RESARE", "RestrictedArea", "RestrictedAreaNavigational", "CTNARE", "CautionArea", "PRCARE",
                    "PrecautionaryArea"});
}
bool explained(const Feature &f) {
    return std::ranges::any_of(f.sourceAttributes, [](const Attribute &a) {
        return a.name == "INFORM" || a.name == "TXTDSC" || a.name.starts_with("information");
    });
}
} // namespace

std::optional<RouteIssue> chartedRule(const Feature &f, bool omissionResolved) {
    const auto issue = [&](RouteStatus status, const char *reason) { return RouteIssue{status, reason, f.id}; };
    if (type(f, {"NAVLNE", "NavigationLine", "RECTRC", "RecommendedTrack"})) {
        auto direction = number(f, "TRAFIC");
        if (!direction)
            direction = number(f, "trafficFlow");
        if (direction && *direction != 4)
            return issue(validatedCandidate, "Charted track with one direction of traffic");
    }
    const auto rule = restriction(f);
    if (rule == Restriction::closed || (rule == Restriction::unknown && f.barrier))
        return issue(prohibitedPassage, "Land, obstruction or prohibited passage");
    if (!regulated(f)) {
        const bool lane = f.id.type.starts_with("TS") || f.objectClass.starts_with("TrafficSeparation");
        if (f.restricted && (lane || rule == Restriction::none || rule == Restriction::unknown))
            return issue(conditional, "Restriction or operation needs confirmation");
        // Most cable areas forbid anchoring and trawling. The chart shows it,
        // and a list of them would hide the rules for a vessel under way.
        if (rule == Restriction::entry)
            return issue(validatedCandidate, "Entry is restricted. Read the rule before you enter");
        if (const auto codes = restrictionCodes(f); codes && concernsPassage(*codes))
            return issue(validatedCandidate, activityRule(*codes));
        if (type(f, {"DRGARE", "DredgedArea"}) && explained(f))
            return issue(validatedCandidate, "Check current controlling depths in the dredged channel");
        if (type(f, {"RECTRC", "RecommendedTrack"}) && explained(f))
            return issue(validatedCandidate, "Read the charted note on the recommended track");
        return {};
    }
    const auto category = number(f, "CATREA");
    if (rule == Restriction::unknown || category == 9 || category == 14)
        return issue(conditional, "Restriction or operation needs confirmation");
    if (!omissionResolved && omitsDetail(f))
        return issue(insufficientEvidence, "The chart leaves out dangers here. Get a more detailed chart");
    if (rule == Restriction::none && type(f, {"CTNARE", "CautionArea", "PRCARE", "PrecautionaryArea"}))
        return issue(validatedCandidate, "Caution area. Read the charted note");
    if (rule == Restriction::entry)
        return issue(validatedCandidate, "Entry is restricted. Read the rule before you enter");
    if (rule == Restriction::none)
        return explained(f) ? issue(validatedCandidate, "Regulated area. Read the rule before you enter")
                            : issue(conditional, "Restriction or operation needs confirmation");
    return issue(validatedCandidate, activityRule(*restrictionCodes(f)));
}

// Adjoining and overlapping charts repeat one regulation, often under another
// spelling of the name. A section can hold several rules, so the text counts.
bool addAdvisory(std::vector<RouteIssue> &advisories, RouteIssue note) {
    const auto plain = [](const std::string &text) {
        std::string letters;
        for (unsigned char c : text)
            if (std::isalnum(c) || c > 127)
                letters += char(std::tolower(c));
        return letters;
    };
    const auto text = plain(note.note);
    const bool regulation = note.note.find(" CFR ") != std::string::npos;
    const auto previous = std::ranges::find_if(advisories, [&](const RouteIssue &known) {
        return known.reason == note.reason && plain(known.note) == text &&
               (regulation || (known.name == note.name && (!text.empty() || !note.name.empty() || known.leg == note.leg)));
    });
    if (previous != advisories.end()) {
        // Shards are read in storage order. Locate the earliest encounter
        // even when the chart covering it was visited last.
        if (!note.leg || (previous->leg && *previous->leg <= *note.leg))
            return false;
        advisories.erase(previous);
    }
    advisories.push_back(std::move(note));
    return true;
}

bool avoidable(const Feature &f) {
    const auto rule = restriction(f);
    return rule == Restriction::entry || (rule == Restriction::none && regulated(f));
}

namespace {
std::string chartedText(const Feature &f, std::initializer_list<std::string_view> keys) {
    std::string text;
    for (auto key : keys)
        if (const auto *value = attribute(f, key); value && !value->empty() && text.find(*value) == std::string::npos)
            text += (text.empty() ? "" : text.back() == '.' ? " " : ". ") + *value;
    // Charts of different scales break the same text at different places.
    const auto blank = [](unsigned char c) { return std::isspace(c); };
    std::ranges::replace_if(text, blank, ' ');
    const auto rest = std::ranges::unique(text, [](char x, char y) { return x == ' ' && y == ' '; });
    text.erase(rest.begin(), rest.end());
    return text;
}
} // namespace
std::string chartedName(const Feature &f) { return chartedText(f, {"OBJNAM", "featureName.name"}); }
std::string chartedNote(const Feature &f) {
    auto text = chartedText(f, {"INFORM", "information.text"});
    for (auto key : {"TXTDSC", "NTXTDS", "information.fileReference"}) {
        const auto *file = attribute(f, key);
        if (!file || file->empty())
            continue;
        const auto found = std::ranges::find(f.supportingText, *file, &Attribute::name);
        // Adjacent cells often give the very same text different filenames.
        // Keep the reference when no complete text could be resolved.
        const auto &note = found != f.supportingText.end() && !found->value.empty() ? found->value : *file;
        if (text.find(note) == std::string::npos)
            text += (text.empty() ? "" : " ") + note;
    }
    // The Hudson security zone has both entry restricted and stopping
    // prohibited (8,25). Its INFORM text only cites the regulation. Keep
    // every listed activity visible even when two charts cite the same CFR.
    const auto codes = restrictionCodes(f);
    if (!codes || codes->none())
        return text;
    if (codes->count() == 1 && (codes->test(8) || codes->test(13) || codes->test(16)) &&
        !type(f, {"CTNARE", "CautionArea", "PRCARE", "PrecautionaryArea"}))
        return text; // Already named by the advisory heading.
    std::string rules;
    for (size_t i = 1; i < codes->size(); ++i)
        if (codes->test(i)) {
            if (!rules.empty())
                rules += ", ";
            rules += ::chart::listedValue("restriction", i);
        }
    return text.empty() ? rules : rules + ". " + text;
}

// A suspension bridge, a viaduct and an aqueduct do not open either.
bool fixedBridge(const Feature &f) {
    const auto *text = attribute(f, "CATBRG");
    if (!type(f, {"BRIDGE"}) || !text)
        return false;
    bool fixed = false;
    const char *at = text->data(), *end = at + text->size();
    do {
        int code{};
        const auto read = std::from_chars(at, end, code);
        if (read.ec != std::errc{} || (read.ptr != end && *read.ptr != ','))
            return false;
        if (code == 1 || (code >= 10 && code <= 12))
            fixed = true;
        else if (code != 9) // A footbridge can be either.
            return false;
        at = read.ptr + 1;
    } while (at < end);
    return fixed;
}

// Everything that suggests a change of the charted clearance needs a person.
bool settledStructure(const Feature &f) {
    for (const auto *attributes : {&f.sourceAttributes, &f.attributes})
        for (const auto &a : *attributes)
            if (a.name == "STATUS" || a.name == "status" || a.name == "CONDTN" || a.name == "condition" ||
                a.name == "TXTDSC" || a.name.starts_with("fixedDateRange") || a.name.starts_with("periodicDateRange") ||
                a.name == "DATEND" || a.name == "DATSTA" || a.name == "PEREND" || a.name == "PERSTA")
                return false;
    const auto grouped = [](const Association &a) {
        return a.layer == "Edge" || a.layer == "ConnectedNode" || a.layer == "C_AGGR" || a.layer == "C_ASSO";
    };
    if (!f.supportingText.empty() || !std::ranges::all_of(f.associations, grouped) || f.modeled || !scaledChart(f.chart))
        return false;
    const auto *note = attribute(f, "INFORM");
    if (!note)
        return true;
    auto text = lowercase(*note);
    // This is about a maintenance platform, whose height the note also gives.
    if (constexpr std::string_view usual = "when in operation"; text.find(usual) != std::string::npos)
        text.erase(text.find(usual), usual.size());
    return std::ranges::none_of(std::array{"construct", "clos", "report", "approx", "operat", "remov", "damag"},
                                [&](const char *word) { return text.find(word) != std::string::npos; });
}

namespace {
// Local metric frame about the first vertex. A deck is small.
struct Deck {
    GeoPoint origin;
    double east, north;
    explicit Deck(GeoPoint at)
        : origin(at), east(111320 * std::cos(at.latitude * std::numbers::pi / 180)), north(111132) {}
    void local(OGRGeometry &g) const { move(g, east, north, -origin.longitude, -origin.latitude); }
    void global(OGRGeometry &g) const {
        move(g, 1 / east, 1 / north, origin.longitude * east, origin.latitude * north);
    }

private:
    static void move(OGRGeometry &g, double sx, double sy, double dx, double dy) {
        struct Shift : OGRDefaultGeometryVisitor {
            double sx, sy, dx, dy;
            using OGRDefaultGeometryVisitor::visit;
            void visit(OGRPoint *p) override {
                p->setX((p->getX() + dx) * sx);
                p->setY((p->getY() + dy) * sy);
            }
        } shift;
        shift.sx = sx, shift.sy = sy, shift.dx = dx, shift.dy = dy;
        g.accept(&shift);
    }
};
using Shape = std::unique_ptr<OGRGeometry>;
Shape parse(const Feature &f) {
    OGRGeometry *raw{};
    if (OGRGeometryFactory::createFromWkb(f.geometryWkb.data(), nullptr, &raw, f.geometryWkb.size(), wkbVariantIso) !=
        OGRERR_NONE)
        return {};
    Shape shape(raw);
    shape->flattenTo2D();
    return shape;
}
// Deck length and direction from the smallest enclosing rectangle.
struct Axis {
    double x{}, y{}, middle{}, length{};
};
std::optional<Axis> deckAxis(const OGRGeometry &deck) {
    const Shape hull(deck.ConvexHull());
    if (!hull || wkbFlatten(hull->getGeometryType()) != wkbPolygon)
        return {};
    const auto *ring = hull->toPolygon()->getExteriorRing();
    std::optional<Axis> best;
    double smallest = std::numeric_limits<double>::infinity();
    for (int i = 1; i < ring->getNumPoints(); ++i) {
        double x = ring->getX(i) - ring->getX(i - 1), y = ring->getY(i) - ring->getY(i - 1);
        const double size = std::hypot(x, y);
        if (size < .01)
            continue;
        x /= size, y /= size;
        double low[2]{1e300, 1e300}, high[2]{-1e300, -1e300};
        for (int j = 0; j < ring->getNumPoints(); ++j) {
            const double at[]{ring->getX(j) * x + ring->getY(j) * y, ring->getY(j) * x - ring->getX(j) * y};
            for (int k = 0; k < 2; ++k)
                low[k] = std::min(low[k], at[k]), high[k] = std::max(high[k], at[k]);
        }
        const double along = high[0] - low[0], across = high[1] - low[1];
        if (along * across >= smallest)
            continue;
        smallest = along * across;
        best = along >= across ? Axis{x, y, (low[0] + high[0]) / 2, along} : Axis{-y, x, (low[1] + high[1]) / 2, across};
    }
    return best;
}
} // namespace

bool chartedSpan(const Feature &f) {
    if (!fixedBridge(f) || f.depths.size() != 1 ||
        f.depths.front().attribute != "VERCLR" || !settledStructure(f))
        return false;
    // ISO WKB of a polygon in either byte order.
    const auto &wkb = f.geometryWkb;
    return wkb.size() > 5 && (wkb[0] ? wkb[1] : wkb[4]) == wkbPolygon;
}

std::optional<double> notedHeight(const Feature &f, double charted) {
    const auto *note = attribute(f, "INFORM");
    if (!note)
        return charted;
    auto text = lowercase(*note);
    // 1,280 meters
    for (size_t i = 1; i + 3 < text.size(); ++i)
        if (const auto digit = [&](size_t at) { return std::isdigit(static_cast<unsigned char>(text[at])) != 0; };
            text[i] == ',' && digit(i - 1) && digit(i + 1) && digit(i + 2) && digit(i + 3))
            text.erase(i, 1);
    // A maintenance platform takes its height from what the rest of the note
    // and the chart leave. Any other height is a limit.
    double reduction = 0;
    constexpr std::string_view reduces = "reduces vertical clearance";
    if (const auto at = text.find(reduces); at != std::string::npos) {
        auto rest = std::string_view(text).substr(at + reduces.size());
        if (rest.starts_with('s'))
            rest.remove_prefix(1);
        const auto heights = heightsIn(rest);
        if (!rest.starts_with(" by ") || heights.empty())
            return {};
        reduction = heights.front();
        for (auto value : heights | std::views::drop(1))
            charted = std::min(charted, value);
        text.resize(at);
    }
    for (auto value : heightsIn(text))
        charted = std::min(charted, value);
    return charted - reduction;
}

// The charted height applies between the ends of the horizontal clearance.
// On a deck of about that length the opening is in the middle. On a longer
// one only a charted fairway shows where it is.
std::optional<std::vector<std::uint8_t>> closedDeck(const Feature &f, std::span<const Feature *const> fairways) {
    Shape deck = parse(f);
    if (!deck || wkbFlatten(deck->getGeometryType()) != wkbPolygon || deck->IsEmpty())
        return {};
    const auto *ring = deck->toPolygon()->getExteriorRing();
    const Deck frame({ring->getX(0), ring->getY(0)});
    frame.local(*deck);
    const auto axis = deckAxis(*deck);
    if (!axis)
        return {};
    const auto width = number(f, "HORCLR");
    if (width && *width >= axis->length)
        return std::vector<std::uint8_t>{};
    Shape closed(deck->clone());
    const auto open = [&](const OGRGeometry &area) { closed.reset(closed ? closed->Difference(&area) : nullptr); };
    if (width && *width * 1.25 >= axis->length) {
        OGRLinearRing strip;
        for (auto [a, b] : {std::pair{-.5, -1.}, {.5, -1.}, {.5, 1.}, {-.5, 1.}}) {
            const double along = axis->middle + a * *width, across = b * 1e5;
            strip.addPoint(axis->x * along - axis->y * across, axis->y * along + axis->x * across);
        }
        strip.closeRings();
        OGRPolygon middle;
        middle.addRing(&strip);
        open(middle);
    }
    for (const auto *fairway : fairways) {
        auto area = parse(*fairway);
        if (!area || area->getDimension() != 2)
            continue;
        frame.local(*area);
        if (area->Intersects(deck.get()))
            open(*area);
    }
    if (!closed)
        return {};
    if (closed->IsEmpty())
        return std::vector<std::uint8_t>{};
    frame.global(*closed);
    std::vector<std::uint8_t> wkb(closed->WkbSize());
    if (closed->exportToWkb(wkbNDR, wkb.data(), wkbVariantIso) != OGRERR_NONE)
        return {};
    return wkb;
}
// Compare adjacent openings of one fixed bridge in one survey. A taller
// opening must be at least as wide and have a usable charted clearance.
bool hasHigherSpan(const Feature &deck, std::span<const Feature *const> spans) {
    const auto name = chartedName(deck);
    const auto width = number(deck, "HORCLR");
    const auto &d = deck.depths.front();
    const auto h = metres(d);
    const auto height = h ? notedHeight(deck, *h) : std::nullopt;
    if (name.empty() || !width || !height || !scaledChart(deck.chart))
        return false;
    for (const auto *other : spans) {
        if (other == &deck || deck.id.fingerprint != other->id.fingerprint ||
            other->depths.front().datum != d.datum || number(*other, "HORCLR").value_or(0) < *width ||
            chartedName(*other) != name)
            continue;
        const auto limit = metres(other->depths.front());
        if (!limit || notedHeight(*other, *limit).value_or(0) <= *height)
            continue;
        const auto gap = ::chart::separation(deck.geometryWkb, other->geometryWkb);
        if (gap && *gap <= 1.)
            return true;
    }
    return false;
}
bool deckFairway(const Feature &f) { return type(f, {"FAIRWY", "Fairway"}) && !f.modeled; }
} // namespace chart_api::chart::routing
