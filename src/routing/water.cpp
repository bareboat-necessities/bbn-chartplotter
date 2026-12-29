#include "water.hpp"
#include <bit>
#include <cmath>
#include <mutex>
#include <numbers>

namespace chart_api::chart::routing {
namespace {
using Geometry = std::unique_ptr<OGRGeometry>;
Geometry parse(std::span<const std::uint8_t> wkb) {
    OGRGeometry *raw{};
    return OGRGeometryFactory::createFromWkb(wkb.data(), nullptr, &raw, wkb.size(), wkbVariantIso) == OGRERR_NONE
               ? Geometry(raw) : Geometry{};
}
constexpr double degree = 111'320;
constexpr std::uint8_t water = 1, assessed = 2, closed = 4, touched = 8, avoided = 16, mixed = 32;

// Two passes give the distance to the nearest marked cell within six percent.
// The result has a border of one cell.
std::vector<std::uint8_t> distances(int width, int height, int limit, const auto &marked) {
    const int stride = width + 2;
    std::vector<std::uint8_t> result(size_t(stride) * (height + 2), std::uint8_t(limit));
    for (int y = 0; y < height; ++y) {
        auto *row = result.data() + size_t(y + 1) * stride + 1;
        const auto *above = row - stride;
        for (int x = 0; x < width; ++x)
            row[x] = marked(size_t(y) * width + x) ? 0 : std::uint8_t(std::min<int>(
                limit, std::min(std::min(row[x - 1], above[x]) + 3, std::min(above[x - 1], above[x + 1]) + 4)));
    }
    for (int y = height; y--;) {
        auto *row = result.data() + size_t(y + 1) * stride + 1;
        const auto *below = row + stride;
        for (int x = width; x--;)
            row[x] = std::uint8_t(std::min<int>(
                row[x], std::min(std::min(row[x + 1], below[x]) + 3, std::min(below[x - 1], below[x + 1]) + 4)));
    }
    return result;
}
} // namespace

std::uint8_t ChartShapes::rank(const Source &chart) {
    return chart.scale > 0 ? std::uint8_t(std::clamp(std::log2(double(chart.scale)) * 8, 0., 253.)) : 254;
}

ChartShapes::ChartShapes(Queries &q, const RoutingRequest &request, std::span<const GeoPosition> points,
                         double tileMetres, std::stop_token stopping)
    : vessel(request.vessel), preferHigherSpan(request.mode == RoutingMode::balanced), stop(std::move(stopping)),
      tile(tileMetres / degree) {
    if (auto opened = Outlines::open(q, request.dataPolicy))
        outlines = std::move(opened).value();
    for (auto p : points)
        ends.emplace_back(p.longitude, p.latitude);
    if (request.accountForTides && request.conditions) {
        const auto &levels = *request.conditions;
        for (const auto &access : levels.confirmedOpen)
            open.push_back(access.feature);
        if (levels.minimumWaterLevelMeters)
            vessel.draftMeters = std::max(.01, *vessel.draftMeters - levels.lowLevel());
        if (levels.maximumLevelAtCrossingsMeters)
            vessel.airDraftMeters = std::max(.01, *vessel.airDraftMeters + levels.highLevel());
    }
}

bool ChartShapes::read(const OGREnvelope &box) {
    const auto number = [&](double x) { return int(std::floor(x / tile)); };
    for (int y = number(box.MinY); y <= number(box.MaxY); ++y)
        for (int x = number(box.MinX); x <= number(box.MaxX); ++x) {
            if (loaded.contains({x, y}))
                continue;
            std::mutex mutex;
            std::vector<Shape> found;
            const GeoBounds bounds{std::max(-180., x * tile), std::max(-90., y * tile), std::min(180., (x + 1) * tile),
                                   std::min(90., (y + 1) * tile)};
            const auto seen = outlines->visit(bounds, [&](const Feature &f) {
                const auto same = [&](const FeatureId &id) {
                    return id.source == f.id.source && id.member == f.id.member && id.type == f.id.type &&
                           id.sourceId == f.id.sourceId;
                };
                if (f.modeled || std::ranges::any_of(open, same))
                    return;
                const bool lane = deckFairway(f), blocked = exclusion(f, vessel).has_value();
                const bool depth = type(f, {"DEPARE", "DepthArea", "DRGARE", "DredgedArea"});
                const bool span = !blocked && chartedSpan(f);
                Shape item{Kind::rule, rank(f.chart), !blocked, {}};
                if (depth || type(f, {"LNDARE", "LandArea", "UNSARE", "UnsurveyedArea"})) {
                    item.kind = Kind::depth;
                    item.passable &= depth;
                } else if (type(f, {"M_QUAL", "QualityOfBathymetricData"})) {
                    item.kind = Kind::survey;
                    item.passable &= routing::number(f, "CATZOC").value_or(6) < 5;
                } else if (blocked) {
                    item.kind = Kind::structure;
                    if (!generalized(f))
                        item.scale = 0;
                } else if (!span && !lane && !avoidable(f)) {
                    return;
                }
                const auto geometry = parse(f.geometryWkb);
                if (!geometry || geometry->IsEmpty())
                    return;
                if (span || lane) {
                    OGREnvelope extent;
                    geometry->getEnvelope(&extent);
                    const std::lock_guard lock(mutex);
                    (span ? spans : fairways).push_back({f, extent});
                }
                if (span || (lane && !avoidable(f)))
                    return;
                if (item.kind == Kind::rule && (geometry->getDimension() != 2 || std::ranges::any_of(ends, [&](const auto &p) {
                        return geometry->Intersects(&p);
                    })))
                    return;
                item.outline = Outline(*geometry);
                const std::lock_guard lock(mutex);
                found.push_back(std::move(item));
            }, stop);
            if (!seen)
                return false;
            for (auto &shape : found)
                add(std::move(shape));
            loaded.emplace(x, y);
        }
    return true;
}

void ChartShapes::add(Shape shape) {
    const auto &item = shapes.emplace_back(std::move(shape));
    const auto number = [&](double x) { return int(std::floor(x / tile)); };
    const auto &box = item.outline.box;
    const int west = number(box.MinX), east = number(box.MaxX), south = number(box.MinY), north = number(box.MaxY);
    if (item.around || (double(east) - west + 1) * (double(north) - south + 1) > 256) {
        others.push_back(&item);
        return;
    }
    for (int y = south; y <= north; ++y)
        for (int x = west; x <= east; ++x)
            tiles[{x, y}].push_back(&item);
}

// Locate the opening of a span against its fairways. A higher one of the same
// bridge serves better than a low one beside it.
void ChartShapes::close(Span &span) {
    span.drawn = true;
    std::vector<const Feature *> lanes, decks;
    OGREnvelope around = span.box;
    around.MinX -= .001, around.MinY -= .001, around.MaxX += .001, around.MaxY += .001;
    for (const auto &lane : fairways)
        if (lane.box.Intersects(around))
            lanes.push_back(&lane.feature);
    for (const auto &other : spans)
        if (other.box.Intersects(around))
            decks.push_back(&other.feature);
    const auto &f = span.feature;
    const bool low = preferHigherSpan && hasHigherSpan(f, decks);
    if (low)
        lower.push_back(span.box);
    const auto rest = low ? std::nullopt : closedDeck(f, lanes);
    if (rest && rest->empty())
        return;
    if (const auto geometry = parse(rest ? *rest : f.geometryWkb); geometry && !geometry->IsEmpty())
        add({Kind::structure, generalized(f) ? rank(f.chart) : std::uint8_t(0), false, Outline(*geometry)});
}

std::optional<std::vector<const ChartShapes::Shape *>> ChartShapes::near(const OGREnvelope &box) {
    if (!outlines || !read(box))
        return {};
    // Drawing a span can read more of them. Those are too far away.
    for (size_t i = 0; i < spans.size(); ++i)
        if (!spans[i].drawn && spans[i].box.Intersects(box)) {
            if (!read(spans[i].box))
                return {};
            close(spans[i]);
        }
    std::vector<const Shape *> result;
    const auto collect = [&](const std::vector<const Shape *> &list) {
        for (const auto *shape : list)
            if (shape->outline.meets(box))
                result.push_back(shape);
    };
    collect(others);
    const auto number = [&](double x) { return int(std::floor(x / tile)); };
    for (int y = number(box.MinY); y <= number(box.MaxY); ++y)
        for (int x = number(box.MinX); x <= number(box.MaxX); ++x)
            if (const auto found = tiles.find({x, y}); found != tiles.end())
                collect(found->second);
    std::ranges::sort(result);
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

bool ChartShapes::underLowerSpan(GeoPosition a, GeoPosition b) const {
    OGRLineString line;
    line.addPoint(a.longitude, a.latitude);
    line.addPoint(b.longitude, b.latitude);
    OGREnvelope extent;
    line.getEnvelope(&extent);
    return std::ranges::any_of(lower, [&](const OGREnvelope &box) {
        return box.Intersects(extent) && OGRPolygon(box).Intersects(&line);
    });
}

const ChartShapes::Shape *ChartShapes::reject(std::span<const std::uint8_t> wkb, std::uint8_t scale, int around) {
    const auto geometry = parse(wkb);
    if (!geometry || geometry->IsEmpty())
        return {};
    Shape shape{Kind::structure, scale, false, Outline(*geometry)};
    shape.around = std::max(1, around);
    add(std::move(shape));
    return &shapes.back();
}

WaterMap::WaterMap(ChartShapes &source, const GeoBounds &region, double metres, Style style)
    : shapes(source), style(style), shift(std::countr_zero(unsigned(style.side))), size(metres) {
    const double south = std::max(-84., region.south), north = std::min(84., region.north);
    const double middle = (south + north) / 2;
    if (region.west < -180 || region.east > 179.9 || !(region.east > region.west) || !(north > south) ||
        std::abs(middle) > 80)
        return;
    grid = {region.west, south, metres / (degree * std::cos(middle * std::numbers::pi / 180)), metres / degree, 0, 0};
    const double wide = std::ceil((region.east - region.west) / grid.dx), high = std::ceil((north - south) / grid.dy);
    if (!(wide * high < 1e11 && wide < 1e6 && high < 1e6))
        return;
    grid.columns = int(wide), grid.rows = int(high);
    const int side = style.side;
    across = (grid.columns + side - 1) / side;
    blocks.resize(size_t(across) * ((grid.rows + side - 1) / side));
}

double WaterMap::east(int row) const {
    return grid.dx * degree * std::cos((grid.south + (row + .5) * grid.dy) * std::numbers::pi / 180);
}

WaterMap::Look WaterMap::look(Cell c) {
    if (!contains(c))
        return {};
    auto &here = blocks[blockOf(c)];
    if (!here) {
        if (failed || !(here = draw(c.x >> shift, c.y >> shift))) {
            failed = true;
            return {};
        }
        ++count;
    }
    const auto i = within(c);
    const auto state = here->state[i];
    const bool open = (state & (water | assessed | closed)) == (water | assessed);
    return {open, !open && (state & mixed), (state & avoided) != 0,
            here->room[i] / float(third)};
}

void WaterMap::bar(Cell c) {
    barred.push_back(c);
    // Blocks drawn before lose their room around it.
    for (int y = c.y - style.reach; y <= c.y + style.reach; ++y)
        for (int x = c.x - style.reach; x <= c.x + style.reach; ++x) {
            const Cell at{x, y};
            if (!contains(at))
                continue;
            if (const auto &block = blocks[blockOf(at)]) {
                const int u = std::abs(x - c.x), v = std::abs(y - c.y);
                auto &room = block->room[within(at)];
                room = std::uint8_t(std::min<int>(room, third * std::max(u, v) + std::min(u, v)));
                if (at == c)
                    block->state[within(at)] = closed | touched;
            }
        }
}

void WaterMap::refresh(const OGREnvelope &box, int around) {
    const auto low = cell({box.MinY, box.MinX}), high = cell({box.MaxY, box.MaxX});
    const int margin = style.reach + around + 1, side = style.side;
    for (int y = std::max(0, low.y - margin) / side; y <= std::min(grid.rows - 1, high.y + margin) / side; ++y)
        for (int x = std::max(0, low.x - margin) / side; x <= std::min(grid.columns - 1, high.x + margin) / side; ++x)
            blocks[size_t(y) * across + x].reset();
}

std::unique_ptr<WaterMap::Block> WaterMap::draw(int column, int row) {
    // The block with a border, so that its distances do not depend on others.
    const int side = style.side, border = style.reach + 1, wide = side + 2 * border;
    const Raster local{grid.west + (column * side - border) * grid.dx, grid.south + (row * side - border) * grid.dy,
                       grid.dx, grid.dy, wide, wide};
    const auto drawings = shapes.near(local.box());
    if (!drawings || shapes.stopping().stop_requested())
        return {};
    using Kind = ChartShapes::Kind;
    const size_t cells = local.count();
    // A single rock does not close a cell much wider than the passage.
    const bool loose = size > 2 * radius(shapes.profile());
    std::vector<std::uint8_t> depthRank(cells, ChartShapes::uncharted), surveyRank(cells, ChartShapes::uncharted),
        state(cells, assessed);
    for (const auto *item : *drawings) {
        if (item->kind != Kind::depth && item->kind != Kind::survey)
            continue;
        auto &ranks = item->kind == Kind::depth ? depthRank : surveyRank;
        const auto bit = item->kind == Kind::depth ? water : assessed;
        // Shoals win over water of the same scale. No branches, for speed.
        const auto keep = std::uint8_t(~bit), set = std::uint8_t(item->passable ? bit : 0), scale = item->scale;
        const auto least = std::uint8_t(scale + (item->passable ? 1 : 0));
        local.fill(item->outline, [&, rank = ranks.data(), state = state.data()](size_t first, size_t last) {
            for (size_t i = first; i < last; ++i) {
                const auto wins = std::uint8_t(rank[i] >= least ? 0xff : 0);
                state[i] = std::uint8_t((wins & ((state[i] & keep) | set)) | (~wins & state[i]));
                rank[i] = std::uint8_t((wins & scale) | (~wins & rank[i]));
            }
        });
    }
    // Mark everything that something closed touches. A structure or a shoal of
    // a smaller scale chart yields to the water of a larger one.
    for (const auto *item : *drawings) {
        if (item->kind == Kind::rule) {
            local.fill(item->outline, [&](size_t i) { state[i] |= avoided; });
        } else if (item->kind != Kind::structure) {
            const auto &ranks = item->kind == Kind::depth ? depthRank : surveyRank;
            const auto marks = std::uint8_t((item->passable ? 0 : touched) | (style.hopeful ? mixed : 0));
            if (marks)
                local.trace(item->outline, [&](size_t i) {
                    if (item->scale <= ranks[i])
                        state[i] |= marks;
                });
        } else {
            const std::uint8_t marks = loose && item->outline.dimension == 0 ? touched : closed | touched;
            const auto mark = [&](size_t i) {
                if (item->scale <= depthRank[i])
                    state[i] |= marks;
            };
            if (const int around = loose ? 0 : item->around) {
                const auto wider = [&](size_t i) {
                    const int x = int(i % wide), y = int(i / wide);
                    for (int v = std::max(0, y - around); v <= std::min(wide - 1, y + around); ++v)
                        for (int u = std::max(0, x - around); u <= std::min(wide - 1, x + around); ++u)
                            mark(size_t(v) * wide + u);
                };
                local.fill(item->outline, wider);
                local.trace(item->outline, wider);
            } else {
                local.fill(item->outline, mark);
                local.trace(item->outline, mark);
                if (style.hopeful)
                    local.trace(item->outline, [&](size_t i) { state[i] |= mixed; });
            }
        }
    }
    for (const auto c : barred) {
        const int x = c.x - column * side + border, y = c.y - row * side + border;
        if (x >= 0 && y >= 0 && x < wide && y < wide)
            state[size_t(y) * wide + x] = closed | touched;
    }
    const auto room = distances(wide, wide, style.reach * third, [&](size_t i) {
        return (state[i] & touched) || (state[i] & (water | assessed | closed)) != (water | assessed);
    });
    auto result = std::make_unique<Block>();
    result->state.resize(size_t(side) * side);
    result->room.resize(size_t(side) * side);
    for (int y = 0; y < side; ++y) {
        std::copy_n(state.data() + size_t(y + border) * wide + border, side, result->state.data() + size_t(y) * side);
        std::copy_n(room.data() + size_t(y + border + 1) * (wide + 2) + border + 1, side,
                    result->room.data() + size_t(y) * side);
    }
    return result;
}
} // namespace chart_api::chart::routing
