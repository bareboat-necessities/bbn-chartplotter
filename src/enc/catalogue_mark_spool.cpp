/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/catalogue_mark_spool.hpp"
#include "enc/portrayal_sqlite.hpp"
#include "scheduler/resource_manager.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstring>
#include <string_view>
#include <type_traits>

namespace chart {
namespace {

constexpr auto pointOrderOffset = 1ULL << 60;
constexpr auto deferredPointOrderOffset = pointOrderOffset + (1ULL << 59);
constexpr std::size_t maxAnchorBytes = 128 * 1024;
constexpr std::size_t maxAnchorPoints = 256;

using portrayal_sqlite::Database;
using portrayal_sqlite::Statement;
using portrayal_sqlite::execute;

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("ENC mark staging canceled");
}

template <typename T, std::size_t Size>
std::span<const std::uint8_t> objectBytes(std::span<const T, Size> values) {
    static_assert(std::is_trivially_copyable_v<T>);
    return {reinterpret_cast<const std::uint8_t*>(values.data()), values.size_bytes()};
}

std::string_view field(const EncPoint& point, std::string_view name) {
    const auto found = std::ranges::find(point.attributes, name, &std::pair<std::string, std::string>::first);
    return found == point.attributes.end() ? std::string_view{} : std::string_view{found->second};
}

void references(std::string_view links, const auto& consume) {
    if (links.starts_with('(') && links.ends_with(')')) {
        const auto delimiter = links.find(':');
        if (delimiter == std::string_view::npos) return;
        links = links.substr(delimiter + 1, links.size() - delimiter - 2);
    }
    while (!links.empty()) {
        const auto delimiter = links.find(',');
        auto id = links.substr(0, delimiter);
        const auto begin = id.find_first_not_of(" \t\r\n");
        if (begin != std::string_view::npos) consume(id.substr(begin, id.find_last_not_of(" \t\r\n") - begin + 1));
        if (delimiter == std::string_view::npos) break;
        links.remove_prefix(delimiter + 1);
    }
}

template <typename T>
void encode(std::vector<std::uint8_t>& output, const T& value) {
    const auto bytes = objectBytes(std::span(&value, 1));
    output.insert(output.end(), bytes.begin(), bytes.end());
}

void encode(std::vector<std::uint8_t>& output, std::string_view value) {
    if (value.size() > maxAnchorBytes || output.size() > maxAnchorBytes - value.size()) {
        throw ResourcePressure("ENC mark attributes exceed the portrayal working set");
    }
    encode(output, static_cast<std::uint32_t>(value.size()));
    const auto bytes = objectBytes(std::span(value.data(), value.size()));
    output.insert(output.end(), bytes.begin(), bytes.end());
}

template <typename T>
T take(std::span<const std::uint8_t>& input) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (input.size() < sizeof(T)) throw std::runtime_error("Invalid staged ENC mark");
    T result{};
    std::memcpy(&result, input.data(), sizeof(T));
    input = input.subspan(sizeof(T));
    return result;
}

std::string takeString(std::span<const std::uint8_t>& input) {
    const auto length = take<std::uint32_t>(input);
    if (input.size() < length) throw std::runtime_error("Invalid staged ENC mark string");
    std::string result(reinterpret_cast<const char*>(input.data()), length);
    input = input.subspan(length);
    return result;
}

std::vector<std::uint8_t> encode(const EncPoint& point) {
    std::vector<std::uint8_t> output;
    encode(output, point.x);
    encode(output, point.y);
    encode(output, std::string_view(point.acronym));
    encode(output, static_cast<std::uint32_t>(point.attributes.size()));
    for (const auto& [code, value] : point.attributes) {
        encode(output, std::string_view(code));
        encode(output, std::string_view(value));
    }
    encode(output, point.motif.has_value());
    if (point.motif) {
        encode(output, std::string_view(point.motif->glyph));
        encode(output, point.motif->metres_per_mm);
        encode(output, point.motif->rotation_degrees);
        encode(output, point.motif->clip);
        encode(output, point.motif->clip_triangle);
        encode(output, point.motif->max_scale);
    }
    encode(output, point.world_units_per_pixel);
    encode(output, point.safety_contour);
    encode(output, std::string_view(point.s101_type));
    encode(output, point.native_s101);
    return output;
}

EncPoint decode(std::span<const std::uint8_t> input) {
    EncPoint point{take<float>(input), take<float>(input), takeString(input), {}};
    const auto count = take<std::uint32_t>(input);
    if (count > input.size() / (2 * sizeof(std::uint32_t))) throw std::runtime_error("Invalid staged ENC attributes");
    point.attributes.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        auto code = takeString(input);
        point.attributes.emplace_back(std::move(code), takeString(input));
    }
    if (take<bool>(input)) {
        point.motif = EncMotif{takeString(input), take<float>(input), take<float>(input),
                              take<std::optional<ChartBounds>>(input),
                              take<SymbolClipTriangle>(input), take<float>(input)};
    }
    point.world_units_per_pixel = take<float>(input);
    point.safety_contour = take<double>(input);
    point.s101_type = takeString(input);
    point.native_s101 = take<bool>(input);
    if (!input.empty()) throw std::runtime_error("Unexpected trailing bytes in staged ENC mark");
    return point;
}

} // namespace

struct CatalogueMarkSpool::Impl {
    Impl(const std::filesystem::path& directory, std::stop_token stop)
        : database(directory / "marks.sqlite", stop,
                  "CREATE TABLE points (ordinal INTEGER PRIMARY KEY, x INTEGER, y INTEGER,"
                                " topmark INTEGER, support INTEGER, shape INTEGER, sector TEXT, scamin TEXT,"
                                " source_record INTEGER, payload BLOB, motif INTEGER);"
                                "CREATE INDEX anchors ON points(motif,x,y,ordinal);"
                                "CREATE TABLE ids (name TEXT PRIMARY KEY, ordinal INTEGER) WITHOUT ROWID;"
                                "CREATE TABLE refs (ordinal INTEGER, reforder INTEGER, name TEXT,"
                                " PRIMARY KEY(ordinal,reforder)) WITHOUT ROWID;"
                                "CREATE TABLE supports (support INTEGER PRIMARY KEY, mark INTEGER);"
                                "CREATE INDEX attached ON supports(mark);"
                                "CREATE TABLE soundings (ordinal INTEGER PRIMARY KEY, payload BLOB);"
                                "CREATE TABLE triangles (source INTEGER, ordinal INTEGER, payload BLOB,"
                                " PRIMARY KEY(source,ordinal)) WITHOUT ROWID;"
                                "CREATE TABLE symbols (priority INTEGER, source INTEGER, ordinal INTEGER,"
                                " relief INTEGER, payload BLOB, PRIMARY KEY(priority,source,ordinal)) WITHOUT ROWID;"
                  "BEGIN;"),
          points(database.get(), "INSERT INTO points VALUES(?,?,?,?,?,?,?,?,?,?,?)"),
          ids(database.get(), "INSERT OR IGNORE INTO ids VALUES(?,?)"),
          refs(database.get(), "INSERT INTO refs VALUES(?,?,?)"),
          soundings(database.get(), "INSERT INTO soundings VALUES(?,?)"),
          triangles(database.get(), "INSERT INTO triangles VALUES(?,?,?)"),
          symbols(database.get(), "INSERT INTO symbols VALUES(?,?,?,?,?)") {}

    void resolveTopmarks() {
        execute(database.get(), "INSERT OR IGNORE INTO supports "
            "SELECT CASE WHEN a.support THEN a.ordinal ELSE b.ordinal END,"
            " CASE WHEN a.topmark THEN a.ordinal ELSE b.ordinal END "
            "FROM refs r JOIN points a ON a.ordinal=r.ordinal JOIN ids i ON i.name=r.name "
            "JOIN points b ON b.ordinal=i.ordinal WHERE (a.topmark AND b.support) OR (a.support AND b.topmark) "
            "ORDER BY r.ordinal,r.reforder;");
        execute(database.get(), "WITH first_mark AS "
            "(SELECT x,y,MIN(ordinal) AS mark FROM points WHERE topmark GROUP BY x,y) "
            "INSERT INTO supports SELECT MIN(p.ordinal),m.mark FROM first_mark m JOIN points p ON p.x=m.x AND p.y=m.y "
            "WHERE p.support AND NOT EXISTS(SELECT 1 FROM supports s WHERE s.support=p.ordinal) "
            "AND NOT EXISTS(SELECT 1 FROM supports s WHERE s.mark=m.mark) GROUP BY m.mark;");
        // A sector group attached to divergent positions was rendered independently
        // by the in-memory portrayal. Preserve that behavior in each anchor batch.
        execute(database.get(), "CREATE TABLE split_sectors(sector TEXT, scamin TEXT,"
            " PRIMARY KEY(sector,scamin)) WITHOUT ROWID;"
            "INSERT INTO split_sectors SELECT sector,scamin FROM points WHERE sector<>'' GROUP BY sector,scamin "
            "HAVING MIN(x)<>MAX(x) OR MIN(y)<>MAX(y);");
    }

    Database database;
    Statement points, ids, refs, soundings, triangles, symbols;
    std::int64_t pointSequence{static_cast<std::int64_t>(pointOrderOffset)};
    std::int64_t deferredPointSequence{static_cast<std::int64_t>(deferredPointOrderOffset)};
    std::int64_t soundingSequence{};
    std::int64_t primitiveSequence{};
};

CatalogueMarkSpool::CatalogueMarkSpool(const std::filesystem::path& directory, std::stop_token stop)
    : impl_(std::make_unique<Impl>(directory, stop)) {}

CatalogueMarkSpool::~CatalogueMarkSpool() = default;

void CatalogueMarkSpool::append(EncPoint point, bool deferred) {
    const auto ordinal = deferred ? impl_->deferredPointSequence++ : impl_->pointSequence++;
    const auto topmark = point.acronym == "TOPMAR";
    const auto support = point.acronym.starts_with("BOY") || point.acronym.starts_with("BCN") ||
        point.acronym == "LITFLT" || (point.acronym == "MORFAC" && field(point, "CATMOR") == "7");
    const auto payload = encode(point);
    int shape = 0;
    if (const auto text = field(point, "TOPSHP"); !text.empty()) {
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), shape);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) shape = 0;
    }
    const auto stringField = [&](std::string_view name) {
        const auto value = field(point, name);
        return value.empty() ? std::string_view{""} : value;
    };
    impl_->points.run(ordinal, std::bit_cast<std::uint32_t>(point.x), std::bit_cast<std::uint32_t>(point.y),
                      topmark, support, shape, stringField("PORTRAYAL_SECTOR_GROUP"), stringField("SCAMIN"),
                      point.source_record, std::span(payload), point.motif.has_value());
    if (const auto name = field(point, "LNAM"); !name.empty()) impl_->ids.run(name, ordinal);
    if (topmark || support) {
        std::int64_t order = 0;
        references(field(point, "LNAM_REFS"), [&](std::string_view id) {
            impl_->refs.run(ordinal, order++, id);
        });
    }
}

void CatalogueMarkSpool::append(Sounding sounding) {
    sounding.sourceOrder = static_cast<std::uint64_t>(impl_->soundingSequence++);
    impl_->soundings.run(sounding.sourceOrder, objectBytes(std::span<const Sounding>(&sounding, 1)));
}

void CatalogueMarkSpool::forEachBatch(float scale, bool chartOne, const std::function<void(EncScene&)>& portray,
                                    std::stop_token stop) {
    auto* database = impl_->database.get();
    impl_->resolveTopmarks();
    EncScene batch;
    batch.compilation_scale = scale;
    {
        Statement soundings(database, "SELECT payload FROM soundings ORDER BY ordinal");
        while (soundings.next()) {
            checkStop(stop);
            auto encoded = soundings.blob(0);
            batch.soundings.push_back(take<Sounding>(encoded));
            if (chartOne && batch.soundings.size() > 1024) {
                throw ResourcePressure("Chart No. 1 annotations exceed the portrayal working set");
            }
            if (!chartOne && batch.soundings.size() == 128) {
                portray(batch);
                batch.soundings.clear();
            }
        }
        if (!chartOne) {
            if (!batch.soundings.empty()) portray(batch);
            batch.soundings.clear();
        }
    }
    if (!chartOne) {
        // Pattern fragments are clipped independently. Their shared pattern
        // origin does not make them a co-located association or label group.
        // The replayed symbols recover portrayal priority and source order.
        Statement motifs(database, "SELECT ordinal,payload,source_record FROM points WHERE motif=1");
        std::size_t bytes{};
        while (motifs.next()) {
            checkStop(stop);
            const auto encoded = motifs.blob(1);
            if (encoded.size() > maxAnchorBytes) throw ResourcePressure("ENC motif exceeds the portrayal working set");
            if (batch.points.size() == 128 || encoded.size() > maxAnchorBytes - bytes) {
                portray(batch);
                batch.points.clear();
                bytes = 0;
            }
            auto motif = decode(encoded);
            motif.sourceOrder = static_cast<std::uint64_t>(motifs.integer(0));
            motif.source_record = static_cast<std::uint32_t>(motifs.integer(2));
            batch.points.push_back(std::move(motif));
            bytes += encoded.size();
        }
        if (!batch.points.empty()) portray(batch);
        batch.points.clear();
    }
    const auto pointOrder = chartOne ? "ORDER BY p.ordinal" : "WHERE p.motif=0 ORDER BY p.x,p.y,p.ordinal";
    const auto pointSql = std::string("SELECT p.ordinal,p.x,p.y,p.payload,p.source_record,"
        " (SELECT CAST(m.shape AS INTEGER) FROM supports s JOIN points m ON m.ordinal=s.mark WHERE s.support=p.ordinal),"
        " (SELECT m.source_record FROM supports s JOIN points m ON m.ordinal=s.mark WHERE s.support=p.ordinal),"
        " EXISTS(SELECT 1 FROM supports s WHERE s.mark=p.ordinal),"
        " EXISTS(SELECT 1 FROM split_sectors s WHERE s.sector=p.sector AND s.scamin=p.scamin) "
        "FROM points p ") + pointOrder;
    Statement points(database, pointSql.c_str());
    const auto maximumBytes = chartOne ? 4 * maxAnchorBytes : maxAnchorBytes;
    const auto maximumPoints = chartOne ? 4 * maxAnchorPoints : maxAnchorPoints;
    std::pair<std::int64_t, std::int64_t> anchor{};
    std::size_t bytes{};
    while (points.next()) {
        checkStop(stop);
        const auto next = std::pair{points.integer(1), points.integer(2)};
        if (!chartOne && !batch.points.empty() && next != anchor) {
            portray(batch);
            batch.points.clear();
            bytes = 0;
        }
        anchor = next;
        const auto encoded = points.blob(3);
        if (encoded.size() > maximumBytes - bytes || batch.points.size() == maximumPoints) {
            throw ResourcePressure(chartOne ? "Chart No. 1 annotations exceed the portrayal working set" :
                                              "Coincident ENC marks exceed the portrayal working set");
        }
        auto point = decode(encoded);
        point.sourceOrder = static_cast<std::uint64_t>(points.integer(0));
        point.source_record = static_cast<std::uint32_t>(points.integer(4));
        if (!points.isNull(5)) point.resolvedTopmark = static_cast<int>(points.integer(5));
        point.resolvedTopmarkRecord = static_cast<std::uint32_t>(points.integer(6));
        point.attachedTopmark = points.integer(7) != 0;
        if (points.integer(8)) {
            std::erase_if(point.attributes, [](const auto& attr) { return attr.first == "PORTRAYAL_SECTOR_GROUP"; });
        }
        batch.points.push_back(std::move(point));
        bytes += encoded.size();
    }
    if (!batch.points.empty() || !batch.soundings.empty()) portray(batch);
    execute(database, "COMMIT");
}

void CatalogueMarkSpool::appendTriangle(std::uint64_t source, std::span<const ChartVertex, 3> vertices) {
    impl_->triangles.run(source, impl_->primitiveSequence++, objectBytes(vertices));
}

void CatalogueMarkSpool::appendSymbol(const SymbolInstance& symbol, std::optional<ReliefKind> relief) {
    impl_->symbols.run(symbol.portrayalPriority, symbol.sourceOrder, impl_->primitiveSequence++,
                       relief ? static_cast<int>(*relief) : -1, objectBytes(std::span(&symbol, 1)));
}


void CatalogueMarkSpool::replayTriangles(const std::function<void(std::span<const ChartVertex, 3>)>& consume,
                                       std::stop_token stop) {
    Statement triangles(impl_->database.get(), "SELECT payload FROM triangles ORDER BY source,ordinal");
    while (triangles.next()) {
        checkStop(stop);
        auto encoded = triangles.blob(0);
        const auto triangle = take<std::array<ChartVertex, 3>>(encoded);
        consume(triangle);
    }
}

void CatalogueMarkSpool::replaySymbols(const std::function<void(const SymbolInstance&, std::optional<ReliefKind>)>& consume,
                                     std::stop_token stop) {
    Statement symbols(impl_->database.get(), "SELECT relief,payload FROM symbols ORDER BY priority,source,ordinal");
    while (symbols.next()) {
        checkStop(stop);
        auto encoded = symbols.blob(1);
        const auto relief = symbols.integer(0);
        consume(take<SymbolInstance>(encoded), relief < 0 ? std::nullopt : std::optional(static_cast<ReliefKind>(relief)));
    }
}

} // namespace chart
