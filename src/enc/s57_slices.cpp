/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s57_slices.hpp"
#include "scheduler/resource_manager.hpp"

#include <cpl_conv.h>
#include <cpl_vsi.h>
#include <sqlite3.h>

#include <algorithm>
#include <array>
#include <bitset>
#include <charconv>
#include <compare>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace chart {
namespace {
namespace fs = std::filesystem;

constexpr std::size_t leaderLength = 24;
constexpr std::size_t maxRoots = 4096;
constexpr char fieldEnd = '\x1e';
constexpr unsigned featureName = 100;

[[noreturn]] void invalidRecord() {
    throw std::runtime_error("Invalid ISO 8211 record in S-57 source");
}

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("S-57 preparation canceled");
}

unsigned decimal(std::string_view text) {
    unsigned value{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) invalidRecord();
    return value;
}

std::uint32_t little(std::string_view text) {
    std::uint32_t value{};
    for (std::size_t index = 0; index < text.size(); ++index) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(text[index])) << (8 * index);
    }
    return value;
}

using Input = std::unique_ptr<VSILFILE, decltype(&VSIFCloseL)>;

std::string_view bytes(std::span<const char> data) {
    return {data.data(), data.size()};
}

class ExchangeRecords {
public:
    ExchangeRecords(const fs::path& path, std::size_t workingBytes)
        : file_(VSIFOpenL(path.c_str(), "rb"), VSIFCloseL), workingBytes_(workingBytes) {
        if (!file_) throw std::runtime_error("Cannot open S-57 source " + path.string());
    }

    bool next() {
        if (reuse_) {
            const auto length = record_.size() - fieldsAt_;
            const auto read = VSIFReadL(record_.data() + fieldsAt_, 1, length, file_.get());
            if (read == 0 && VSIFEofL(file_.get())) return false;
            if (!length || read != length) invalidRecord();
            return true;
        }
        std::array<char, leaderLength> leader;
        const auto read = VSIFReadL(leader.data(), 1, leader.size(), file_.get());
        if ((read == 0 && VSIFEofL(file_.get())) || (read != 0 && leader[0] == '^')) return false;
        if (read != leader.size()) invalidRecord();
        fieldsAt_ = decimal(bytes(leader).substr(12, 5));
        if (fieldsAt_ <= leaderLength) invalidRecord();
        tagLength_ = digit(leader[23]);
        sizeLength_ = digit(leader[20]);
        offsetLength_ = digit(leader[21]);
        entryWidth_ = tagLength_ + sizeLength_ + offsetLength_;
        if ((fieldsAt_ - leaderLength - 1) % entryWidth_ != 0) invalidRecord();

        record_.assign(leader.begin(), leader.end());
        readBytes(fieldsAt_);
        if (record_[fieldsAt_ - 1] != fieldEnd) invalidRecord();
        auto length = static_cast<std::size_t>(decimal(bytes(leader).substr(0, 5)));
        if (!length) {
            length = fieldsAt_;
            for (auto index = leaderLength; index + entryWidth_ <= fieldsAt_ - 1; index += entryWidth_) {
                const auto [offset, size] = extent(index);
                length = std::max(length, offset + size);
            }
        }
        readBytes(length);
        reuse_ = leader[6] == 'R';
        if (reuse_) record_[6] = 'D';
        return true;
    }

    char type() const { return record_[6]; }
    std::string_view record() const { return bytes(record_); }
    std::size_t fieldCount() const { return (fieldsAt_ - leaderLength - 1) / entryWidth_; }
    // GDAL clones the input bytes and field descriptors, then materializes geometry and indexes.
    std::size_t workingCost() const { return record_.size() * 8 + fieldCount() * 128 + 512; }

    template<class Consume>
    void fields(const Consume& consume) const {
        for (auto index = leaderLength; index + entryWidth_ <= fieldsAt_ - 1; index += entryWidth_) {
            const auto [offset, size] = extent(index);
            if (offset > record_.size() || size > record_.size() - offset) invalidRecord();
            auto value = bytes(record_).substr(offset, size);
            if (!value.empty() && value.back() == fieldEnd) value.remove_suffix(1);
            consume(bytes(record_).substr(index, tagLength_), value);
        }
    }

private:
    static unsigned digit(char value) {
        if (value < '1' || value > '9') invalidRecord();
        return static_cast<unsigned>(value - '0');
    }

    [[nodiscard]] std::pair<std::size_t, std::size_t> extent(std::size_t index) const {
        const auto entry = bytes(record_).substr(index + tagLength_, sizeLength_ + offsetLength_);
        return {fieldsAt_ + decimal(entry.substr(sizeLength_)), decimal(entry.substr(0, sizeLength_))};
    }

    void readBytes(std::size_t length) {
        const auto previous = record_.size();
        if (length < previous) invalidRecord();
        if (length > workingBytes_) throw ResourcePressure("An S-57 source record exceeds the preparation budget");
        record_.resize(length);
        if (VSIFReadL(record_.data() + previous, 1, length - previous, file_.get()) != length - previous) {
            invalidRecord();
        }
    }

    Input file_;
    std::size_t workingBytes_;
    std::vector<char> record_;
    std::size_t fieldsAt_{};
    std::size_t tagLength_{}, sizeLength_{}, offsetLength_{}, entryWidth_{};
    bool reuse_{};
};

struct RecordKey {
    unsigned name{};
    std::uint32_t id{};
    auto operator<=>(const RecordKey&) const = default;
};

bool spatial(unsigned name) {
    return name == 110 || name == 120 || name == 130 || name == 140;
}

class SliceFiles {
public:
    explicit SliceFiles(const fs::path& workspace) {
        fs::create_directories(workspace);
        auto pattern = (workspace / ".enc-preparation-XXXXXX").string();
        if (!mkdtemp(pattern.data())) throw std::runtime_error("Cannot create S-57 preparation directory");
        directory_ = std::move(pattern);
    }
    ~SliceFiles() {
        std::error_code ignored;
        fs::remove_all(directory_, ignored);
    }
    SliceFiles(const SliceFiles&) = delete;
    SliceFiles& operator=(const SliceFiles&) = delete;
    const fs::path& path() const { return directory_; }

private:
    fs::path directory_;
};

void sqliteCheck(sqlite3* database, int result) {
    if (result != SQLITE_OK) {
        throw std::runtime_error(std::string("S-57 preparation index: ") + sqlite3_errmsg(database));
    }
}

void sql(sqlite3* database, const char* statement) {
    sqliteCheck(database, sqlite3_exec(database, statement, nullptr, nullptr, nullptr));
}

class Statement {
public:
    Statement(sqlite3* database, const char* source) : database_(database) {
        sqliteCheck(database, sqlite3_prepare_v2(database, source, -1, &statement_, nullptr));
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    template<class... Values>
    void integers(Values... values) {
        int column = 0;
        (sqliteCheck(database_, sqlite3_bind_int64(statement_, ++column, values)), ...);
    }
    void blob(int column, std::string_view bytes) {
        sqliteCheck(database_, sqlite3_bind_blob64(statement_, column, bytes.data(), bytes.size(), SQLITE_TRANSIENT));
    }
    bool row() {
        const auto result = sqlite3_step(statement_);
        if (result == SQLITE_ROW) return true;
        if (result != SQLITE_DONE) sqliteCheck(database_, result);
        return false;
    }
    void run() {
        if (row()) throw std::logic_error("Unexpected S-57 index query result");
        reset();
    }
    void reset() {
        sqliteCheck(database_, sqlite3_reset(statement_));
        sqliteCheck(database_, sqlite3_clear_bindings(statement_));
    }
    sqlite3_int64 integer(int index) const { return sqlite3_column_int64(statement_, index); }
    std::string_view blob(int index) const {
        return {static_cast<const char*>(sqlite3_column_blob(statement_, index)),
                static_cast<std::size_t>(sqlite3_column_bytes(statement_, index))};
    }

private:
    sqlite3* database_;
    sqlite3_stmt* statement_{};
};

std::bitset<1 << 16> knownClasses() {
    std::string file = "s57objectclasses";
    const std::string_view profile = CPLGetConfigOption("S57_PROFILE", "");
    if (!profile.empty()) {
        file += '_';
        file += profile == "Additional_Military_Layers" ? "aml" : profile == "Inland_Waterways" ? "iw" : profile;
    }
    file += ".csv";
    auto open = [](std::string_view name) {
        const auto* directory = CPLGetConfigOption("S57_CSV", nullptr);
        const auto* shared = CPLFindFile("gdal", std::string(name).c_str());
        const auto path = directory ? fs::path(directory) / name : fs::path(shared ? shared : "");
        return Input(path.empty() ? nullptr : VSIFOpenL(path.c_str(), "rb"), VSIFCloseL);
    };
    auto input = open(file);
    if (!input && (profile == "Additional_Military_Layers" || profile == "Inland_Waterways")) {
        input = open("s57objectclasses.csv");
    }
    if (!input) throw std::runtime_error("Cannot find GDAL's S-57 object classes for bounded preparation");
    std::bitset<1 << 16> result;
    while (const auto* line = CPLReadLineL(input.get())) {
        const std::string_view text(line);
        unsigned code{};
        const auto number = text.substr(0, text.find(','));
        const auto parsed = std::from_chars(number.data(), number.data() + number.size(), code);
        if (parsed.ec == std::errc{} && parsed.ptr == number.data() + number.size() && code < result.size()) {
            result.set(code);
        }
    }
    return result;
}

std::string updateExtension(unsigned number) {
    auto text = std::to_string(number);
    return "." + std::string(3 - text.size(), '0') + text;
}

class SliceIndex {
public:
    SliceIndex(const fs::path& databasePath, std::size_t workingBytes, std::stop_token stop)
        : workingBytes_(workingBytes), stop_(stop) {
        sqlite3* raw{};
        const auto result = sqlite3_open(databasePath.c_str(), &raw);
        database_.reset(raw);
        sqliteCheck(raw, result);
        sql(raw, R"sql(
            PRAGMA journal_mode=OFF;
            PRAGMA synchronous=OFF;
            PRAGMA cache_size=-1024;
            PRAGMA temp_store=FILE;
            PRAGMA temp.cache_size=-1024;
            PRAGMA mmap_size=0;
            CREATE TABLE payload(file INTEGER, position INTEGER, name INTEGER, id INTEGER, cost INTEGER, bytes BLOB,
                                 PRIMARY KEY(file, position)) WITHOUT ROWID;
            CREATE INDEX payload_record ON payload(name,id,file);
            CREATE TABLE keys(name INTEGER, id INTEGER, class INTEGER, alive INTEGER,
                              PRIMARY KEY(name,id)) WITHOUT ROWID;
            CREATE TABLE links(name INTEGER, id INTEGER, child_name INTEGER, child_id INTEGER,
                               PRIMARY KEY(name,id,child_name,child_id)) WITHOUT ROWID;
            CREATE TEMP TABLE roots(name INTEGER, id INTEGER, PRIMARY KEY(name,id)) WITHOUT ROWID;
            CREATE TEMP TABLE selected(name INTEGER, id INTEGER, PRIMARY KEY(name,id)) WITHOUT ROWID;
        )sql");
        sqlite3_progress_handler(raw, 1000, [](void* token) {
            return static_cast<std::stop_token*>(token)->stop_requested() ? 1 : 0;
        }, &stop_);
    }

    void ingest(const fs::path& base) {
        const auto classes = knownClasses();
        Statement payload(db(), "INSERT INTO payload VALUES(?,?,?,?,?,?)");
        Statement key(db(), R"sql(
            INSERT INTO keys VALUES(?1,?2,?3,?4<>2) ON CONFLICT(name,id) DO UPDATE SET
            class=CASE WHEN ?4=1 THEN excluded.class ELSE keys.class END,
            alive=CASE WHEN ?4 IN (1,2) THEN excluded.alive ELSE keys.alive END
        )sql");
        Statement link(db(), "INSERT OR IGNORE INTO links VALUES(?,?,?,?)");
        sql(db(), "BEGIN");
        for (unsigned update = 0; update < 1000; ++update) {
            checkStop(stop_);
            auto path = base;
            path.replace_extension(updateExtension(update));
            VSIStatBufL info;
            if (update != 0 && (VSIStatL(path.c_str(), &info) != 0 || !VSI_ISREG(info.st_mode))) break;
            ++fileCount_;
            ExchangeRecords input(path, workingBytes_);
            std::size_t position = 0;
            if (!input.next() || input.type() != 'L') invalidRecord();
            addPayload(payload, input, update, position++, {});
            while (input.next()) {
                checkStop(stop_);
                RecordKey record;
                unsigned objectClass{};
                unsigned operation{};
                input.fields([&](std::string_view name, std::string_view value) {
                    if (name == "FRID" || name == "VRID") {
                        const bool feature = name == "FRID";
                        if (record.name || value.size() < (feature ? 12U : 8U)) invalidRecord();
                        record = {little(value.substr(0, 1)), little(value.substr(1, 4))};
                        if ((feature && record.name != featureName) || (!feature && !spatial(record.name))) {
                            invalidRecord();
                        }
                        if (feature) objectClass = little(value.substr(7, 2));
                        operation = little(value.substr(feature ? 11 : 7, 1));
                    }
                });
                if (record.name) {
                    const auto order = record.name == featureName
                        ? (classes.test(objectClass) ? objectClass : 65536U) : 0U;
                    key.integers(record.name, record.id, order, update == 0 ? 1 : operation);
                    key.run();
                    input.fields([&](std::string_view name, std::string_view value) {
                        unsigned width{};
                        if (name == "FSPT" && record.name == featureName) width = 8;
                        if (name == "VRPT" && record.name == 130) width = 9;
                        if (!width) return;
                        if (value.size() % width != 0) invalidRecord();
                        for (std::size_t start = 0; start < value.size(); start += width) {
                            const auto kind = little(value.substr(start, 1));
                            if ((name == "FSPT" && spatial(kind)) || (name == "VRPT" && kind == 120)) {
                                link.integers(record.name, record.id, kind, little(value.substr(start + 1, 4)));
                                link.run();
                            }
                        }
                    });
                }
                addPayload(payload, input, update, position++, record);
            }
        }
        sql(db(), "CREATE INDEX key_order ON keys((name=100),name,class,id); COMMIT");
    }

    void read(const fs::path& destination, const S57SliceConsumer& consume, bool coverageOnly = false) {
        // 302 is the S-57 object class code for M_COVR.
        // GDAL emits primitive layers first, then feature classes and the
        // generic layer. Its record indexes are ordered by RCID within a layer.
        Statement roots(db(), coverageOnly ? "SELECT name,id FROM keys WHERE name=100 AND class=302 ORDER BY id" :
                                            "SELECT name,id FROM keys ORDER BY (name=100),name,class,id");
        Statement addRoot(db(), "INSERT INTO roots VALUES(?,?)");
        std::vector<RecordKey> pending;
        pending.reserve(maxRoots);
        bool visited = false;
        auto batchSize = maxRoots;
        for (;;) {
            pending.clear();
            while (pending.size() < maxRoots && roots.row()) {
                pending.push_back({static_cast<unsigned>(roots.integer(0)),
                                   static_cast<std::uint32_t>(roots.integer(1))});
            }
            if (pending.empty()) break;
            std::span<const RecordKey> remaining(pending);
            while (!remaining.empty()) {
                checkStop(stop_);
                auto count = std::min(batchSize, remaining.size());
                auto cost = select(remaining.first(count), addRoot);
                while (cost > workingBytes_) {
                    if (count == 1) throw ResourcePressure("An S-57 record and its geometry exceed the preparation budget");
                    count /= 2;
                    cost = select(remaining.first(count), addRoot);
                }
                if (count < remaining.size()) {
                    batchSize = cost <= workingBytes_ / 2 ? std::min(maxRoots, count * 2) : count;
                }
                writeSlice(destination);
                std::vector<RecordKey> output(remaining.begin(), remaining.begin() + count);
                std::ranges::sort(output);
                consume(destination, [&](unsigned name, std::uint32_t id) {
                    return std::ranges::binary_search(output, RecordKey{name, id});
                });
                visited = true;
                remaining = remaining.subspan(count);
            }
            if (pending.size() < maxRoots) break;
        }
        if (!visited) {
            if (select({}, addRoot) > workingBytes_) throw ResourcePressure("S-57 metadata exceeds the preparation budget");
            writeSlice(destination);
            consume(destination, [](unsigned, std::uint32_t) { return false; });
        }
    }

private:
    sqlite3* db() const { return database_.get(); }

    static void addPayload(Statement& insert, const ExchangeRecords& input, unsigned update, std::size_t position,
                           RecordKey key) {
        insert.integers(update, position, key.name, key.id, input.workingCost());
        insert.blob(6, input.record());
        insert.run();
    }

    std::size_t select(std::span<const RecordKey> roots, Statement& addRoot) {
        sql(db(), "DELETE FROM roots; DELETE FROM selected");
        for (const auto& record : roots) {
            addRoot.integers(record.name, record.id);
            addRoot.run();
        }
        // A deleted root still needs its record history for GDAL to validate
        // the update. Its deleted geometry needs no linked records.
        sql(db(), R"sql(
            WITH RECURSIVE closure(name,id) AS (
                SELECT name,id FROM roots
                UNION SELECT l.child_name,l.child_id FROM closure c
                JOIN keys k ON k.name=c.name AND k.id=c.id AND k.alive
                JOIN links l ON l.name=c.name AND l.id=c.id
            )
            INSERT INTO selected SELECT name,id FROM closure
        )sql");
        Statement memory(db(), R"sql(
            SELECT (SELECT COALESCE(SUM(p.cost),0) FROM selected s
                    CROSS JOIN payload p INDEXED BY payload_record
                    WHERE p.name=s.name AND p.id=s.id)
                 + (SELECT COALESCE(SUM(cost),0) FROM payload INDEXED BY payload_record
                    WHERE name=0 AND id=0)
        )sql");
        if (!memory.row()) throw std::runtime_error("Cannot measure S-57 slice memory");
        return static_cast<std::size_t>(memory.integer(0));
    }

    void writeSlice(const fs::path& base) const {
        Statement contents(db(), R"sql(
            SELECT position,bytes FROM (
                SELECT p.position,p.bytes FROM selected s
                CROSS JOIN payload p INDEXED BY payload_record
                WHERE p.name=s.name AND p.id=s.id AND p.file=?1
                UNION ALL
                SELECT position,bytes FROM payload INDEXED BY payload_record
                WHERE name=0 AND id=0 AND file=?1
            ) ORDER BY position
        )sql");
        for (unsigned number = 0; number < fileCount_; ++number) {
            auto path = base;
            path.replace_extension(updateExtension(number));
            std::ofstream output(path, std::ios::binary);
            output.exceptions(std::ios::badbit | std::ios::failbit);
            contents.integers(number);
            while (contents.row()) {
                checkStop(stop_);
                const auto block = contents.blob(1);
                output.write(block.data(), block.size());
            }
            output.close();
            contents.reset();
        }
    }

    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database_{nullptr, sqlite3_close};
    std::size_t workingBytes_;
    std::stop_token stop_;
    unsigned fileCount_{};
};

} // namespace

std::optional<std::size_t> wholeS57CellWorkingBytes(const std::filesystem::path& base,
    std::span<const unsigned> updates, std::size_t workingLimit, std::size_t scanBytes, std::stop_token stop) {
    auto remaining = workingLimit;
    const auto account = [&](unsigned update) {
        checkStop(stop);
        auto path = base;
        path.replace_extension(updateExtension(update));
        try {
            ExchangeRecords input(path, scanBytes);
            if (!input.next() || input.type() != 'L') invalidRecord();
            do {
                checkStop(stop);
                const auto cost = input.workingCost();
                if (cost > remaining) return false;
                remaining -= cost;
            } while (input.next());
            return true;
        } catch (const ResourcePressure&) {
            return false;
        }
    };
    if (!account(0) || !std::ranges::all_of(updates, account)) return std::nullopt;
    return workingLimit - remaining;
}

void visitS57Slices(const fs::path& base, const fs::path& workspace, std::size_t workingBytes, std::stop_token stop,
                    const S57SliceConsumer& consume) {
    const SliceFiles scratch(workspace);
    SliceIndex index(scratch.path() / "index.sqlite", workingBytes, stop);
    index.ingest(base);
    index.read(scratch.path() / base.filename(), consume);
}

void visitS57InventorySlices(const std::filesystem::path& base, const std::filesystem::path& workspace,
                             std::size_t workingBytes, std::stop_token stop, const S57InventoryConsumer& consume) {
    const SliceFiles scratch(workspace);
    SliceIndex index(scratch.path() / "index.sqlite", workingBytes, stop);
    index.ingest(base);
    const auto destination = scratch.path() / base.filename();
    bool covered = false;
    index.read(destination, [&](const auto& slice, const auto&) {
        covered |= consume(slice, S57InventoryPass::coverage);
    }, true);
    if (!covered) {
        index.read(destination, [&](const auto& slice, const auto&) {
            consume(slice, S57InventoryPass::extent);
        });
    }
}

} // namespace chart
