// Linux benchmark. Build this same file against each revision's public API.
#include "charts/feature_store.hpp"
#include "util/xxhash64.hpp"

#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <iostream>
#include <random>

namespace {
using namespace chart;
using Clock = std::chrono::steady_clock;

struct Digest {
    Xxh64 hash;
    template<class T> void scalar(T value) { hash.add(&value, sizeof(value)); }
    void text(std::string_view value) {
        scalar(value.size());
        if (!value.empty()) hash.add(value.data(), value.size());
    }
    void fields(const std::vector<FeatureAttribute>& fields) {
        scalar(fields.size());
        for (const auto& field : fields) {
            text(field.code);
            scalar(field.value().index());
            std::visit([&]<class T>(const T& value) {
                if constexpr (std::is_arithmetic_v<T>) scalar(value);
                else if constexpr (std::is_same_v<T, std::string>) text(value);
                else if constexpr (std::is_same_v<T, std::vector<std::string>>) {
                    scalar(value.size());
                    for (const auto& item : value) text(item);
                } else if constexpr (std::is_same_v<T, std::vector<double>> ||
                                     std::is_same_v<T, std::vector<std::int64_t>>) {
                    scalar(value.size());
                    for (auto item : value) scalar(item);
                } else if constexpr (!std::is_same_v<T, std::monostate>) std::abort();
            }, field.value());
        }
    }
    void metadata(const DatasetMetadata& m) {
        scalar(m.standard);
        text(m.cell); text(m.edition); text(m.update); text(m.producer); text(m.horizontalCrs);
        text(m.depthUnits); text(m.elevationUnits); text(m.depthDatum); text(m.elevationDatum);
        scalar(m.compilationScale); scalar(m.usageBand); fields(m.sourceAttributes);
    }
    void record(const ChartFeature& r) {
        scalar(r.kind); text(r.sourceId); text(r.sourceType); text(r.type); text(r.conversion);
        fields(r.attributes); fields(r.sourceAttributes);
        scalar(r.links.size());
        for (const auto& l : r.links) {
            scalar(l.kind); text(l.targetLayer); text(l.targetId); text(l.association); text(l.role);
        }
        scalar(bool(r.bounds));
        if (r.bounds) scalar(*r.bounds);
        scalar(r.scaleMinimum); scalar(r.scaleMaximum);
        scalar(r.geometry.size());
        if (!r.geometry.empty()) hash.add(r.geometry.data(), r.geometry.size());
    }
};

struct Sample {
    DatasetVersionRef version;
    std::size_t ordinal;
    FeatureQueryExtent extent;
};

template<class F>
double p95(const char* metric, std::size_t n, F work) {
    std::vector<double> times;
    for (std::size_t i = 0; i < n; ++i) {
        const auto start = Clock::now();
        work(i);
        times.push_back(std::chrono::duration<double, std::micro>(Clock::now() - start).count());
    }
    std::cout << '"' << metric << "_samples\":[";
    for (std::size_t i = 0; i < n; ++i) std::cout << (i ? "," : "") << times[i];
    std::cout << "],";
    std::ranges::sort(times);
    return times[(n * 95 - 1) / 100];
}

std::vector<DatasetVersionRef> versions(const char* path) {
    sqlite3* db{};
    if (sqlite3_open_v2(path, &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) throw std::runtime_error("open");
    sqlite3_stmt* statement{};
    if (sqlite3_prepare_v2(db, "SELECT source, member, fingerprint FROM dataset ORDER BY cell", -1,
                           &statement, nullptr) != SQLITE_OK) throw std::runtime_error("prepare");
    const auto text = [&](int i) { return reinterpret_cast<const char*>(sqlite3_column_text(statement, i)); };
    std::vector<DatasetVersionRef> keys;
    while (sqlite3_step(statement) == SQLITE_ROW) keys.push_back({text(0), text(1), text(2)});
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return keys;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const auto keys = versions(argv[1]);
    FeatureStore store(argv[1], FeatureStore::Mode::readOnly);
    Digest model, queries;
    std::mt19937 rng(19);
    std::vector<Sample> samples;
    std::size_t count{}, eligible{};
    for (const auto& key : keys) {
        const auto records = store.records(key).value();
        model.metadata(records.metadata);
        std::size_t ordinal = 0;
        records.replay([&](const ChartFeature& r) {
            model.record(r);
            if (r.kind == RecordKind::feature && r.bounds && r.bounds->minX > -179 && r.bounds->minX < 179 &&
                r.bounds->minY > -89 && r.bounds->minY < 89) {
                const auto x = r.bounds->minX, y = r.bounds->minY;
                const auto index = eligible < 512 ? eligible : rng() % (eligible + 1);
                if (index < 512) {
                    Sample sample{key, ordinal, {x - .002, y - .002, x + .002, y + .002}};
                    if (index == samples.size()) samples.push_back(sample);
                    else samples[index] = sample;
                }
                ++eligible;
            }
            ++ordinal;
        });
        count += ordinal;
    }
    if (samples.empty()) return 3;
    std::shuffle(samples.begin(), samples.end(), rng);
    const auto start = Clock::now();
    std::size_t replayed{};
    for (const auto& key : keys) store.records(key).value().replay([&](const auto&) { ++replayed; });
    const auto seconds = std::chrono::duration<double>(Clock::now() - start).count();
    if (count != replayed) return 4;
    std::cout << '{';
    const auto get = p95("get", samples.size(), [&](int i) {
        const auto& s = samples[i];
        if (!store.recordAtOrdinal(s.version, s.ordinal)) throw std::runtime_error("missing record");
    });
    const auto inspect = p95("inspect", samples.size(), [&](int i) {
        const auto& s = samples[i];
        const auto result = store.inspect(s.version, s.ordinal, {}, 4 * 1024 * 1024);
        if (!result || !result->record) throw std::runtime_error("inspection");
        queries.record(result->record->feature);
        queries.text(result->record->name);
    });
    const auto search = [&](const FeatureSearch& query) {
        const auto results = store.search(query);
        queries.scalar(results.size());
        for (const auto& hit : results) {
            queries.text(hit.cell); queries.text(hit.sourceId); queries.text(hit.sourceType);
            queries.text(hit.type); queries.text(hit.name);
        }
    };
    constexpr const char* terms[]{"harbour", "bridge", "road", "anchorage", "cala", "Palma", "Port de", "Weser",
        "Pittsburgh", "River", "New York", "east", "light", "beacon", "coastline", "park", "marina", "sand",
        "red", "green", "bay", "rock", "Gibraltar", "canal"};
    const auto text = p95("text", 3 * std::size(terms), [&](int i) { search({terms[i % std::size(terms)], {}, {}, 25}); });
    const auto spatial = p95("spatial", 128, [&](int i) { search({{}, {}, samples[i % samples.size()].extent, 25}); });
    std::cout << "\"records\":" << count << ",\"seconds\":" << seconds << ",\"get_us\":" << get
              << ",\"inspect_us\":" << inspect << ",\"text_us\":" << text << ",\"spatial_us\":" << spatial
              << ",\"model\":\"" << model.hash.value() << "\",\"queries\":\"" << queries.hash.value() << "\"}\n";
}
