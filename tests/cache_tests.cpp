/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/cache_paths.hpp"
#include "cache/freshness.hpp"
#include "cache/source_fingerprint.hpp"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace {

using namespace chart;
namespace fs = std::filesystem;

void expect(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

struct Scratch {
    fs::path root;
    Scratch() {
        auto path = (fs::temp_directory_path() / "chart_api-cache-XXXXXX").string();
        if (!mkdtemp(path.data())) throw std::runtime_error("Cannot create cache directory");
        root = path;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

void publication(const fs::path& root) {
    const auto file = root / "nested" / "entry.bin";
    const std::vector<std::uint8_t> initial{1, 2, 3};
    publishFile(file, {initial});
    fs::path abandoned;
    {
        StagedFile pending(file);
        abandoned = pending.path();
        expect(fs::is_regular_file(abandoned) && readWholeFile(file, 3) == initial,
               "A staged write replaced the current file before publication");
    }
    expect(!fs::exists(abandoned), "Abandoned staging file was not removed");
    auto old = openCacheReadStream(file);
    publishFile(file, {std::span(initial).last(1), std::span(initial).first(2)}, true);
    expect(std::fgetc(old.get()) == 1 && readWholeFile(file, 3) == std::vector<std::uint8_t>{3, 1, 2},
           "Replacement must preserve open readers and publish all parts in order");
    bool rejected = false;
    try {
        (void)readWholeFile(file, 2);
    } catch (const std::runtime_error&) {
        rejected = true;
    }
    expect(rejected, "Bounded cache read accepted an oversized file");
}

void locks(const fs::path& root) {
    const auto path = root / "entry.lock";
    {
        const CacheLock held(path, {});
        bool busy = false;
        try {
            const CacheLock contender(path, {}, LOCK_EX | LOCK_NB);
        } catch (const std::system_error& error) {
            busy = error.code() == std::errc::operation_would_block;
        }
        expect(busy, "A nonblocking cache writer bypassed the lease");
    }
    const CacheLock released(path, {}, LOCK_EX | LOCK_NB);
}

void fingerprints(const fs::path& root) {
    const auto file = root / "fixture.dat";
    std::ofstream(file) << "abc";
    const auto key = fingerprintSources({file}, {}, {}, root);
    expect(key == "4cce98f1c8fbdd4625b26d6de58a620ec93d690c815bb7a951673a2a4801d837",
           "The filename, size or content digest encoding changed");
    expect(isCacheDigest(key) && !isCacheDigest("a") && !isCacheDigest(std::string(64, 'A')),
           "Only lowercase SHA-256 keys should be accepted");
    expect(fs::is_directory(root / "fingerprints") && !fs::is_empty(root / "fingerprints"),
           "The source digest was not published");
    expect(fingerprintSources({file}, {}, {}, root) == key &&
           fingerprintSources({file}, {}, "edition", root) != key, "Source context was lost");
    // A fresh file is not yet recorded by its timestamp, which a same-size
    // replacement within the clock's resolution could share.
    const auto timestamp = fs::last_write_time(file);
    const auto replacement = root / "replacement";
    std::ofstream(replacement) << "xyz";
    fs::last_write_time(replacement, timestamp);
    fs::rename(replacement, file);
    expect(fingerprintSources({file}, {}, {}, root) != key, "A replacement reused a stale digest");
    std::ofstream(file) << "abc";
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(1));
    expect(fingerprintSources({file}, {}, {}, root) == key, "A restored file was not recognized");

    // A copy of the cache that keeps timestamps, on any machine or system,
    // reuses the digest by place, size and modification time. Each copy
    // holds other bytes of the same size to prove that it is not read.
    const auto copied = [&](std::string_view name, fs::file_time_type modified) {
        const auto copy = root / name;
        fs::create_directories(copy);
        fs::copy(root / "fingerprints", copy / "fingerprints");
        std::ofstream(copy / "fixture.dat") << "xyz";
        fs::last_write_time(copy / "fixture.dat", modified);
        return fingerprintSources({copy / "fixture.dat"}, {}, {}, copy);
    };
    const auto modified = fs::last_write_time(file);
    expect(copied("copy", modified) == key, "A copied cache read its sources again");
    // Archives may keep whole seconds only.
    expect(copied("seconds", std::chrono::floor<std::chrono::seconds>(modified)) == key,
           "A copy with whole-second times read its sources again");
    expect(copied("later", modified + std::chrono::seconds(1)) != key &&
           copied("fraction", modified + std::chrono::nanoseconds(1)) != key,
           "A copy with another modification time reused a stale digest");
    const auto elsewhere = root / "elsewhere";
    fs::create_directories(elsewhere / "nested");
    std::ofstream(elsewhere / "nested" / "fixture.dat") << "xyz";
    fs::last_write_time(elsewhere / "nested" / "fixture.dat", modified);
    fs::copy(root / "fingerprints", elsewhere / "fingerprints");
    expect(fingerprintSources({elsewhere / "nested" / "fixture.dat"}, {}, {}, elsewhere) != key,
           "A file at another place in the cache reused a stale digest");

    // A link in the cache to a file elsewhere is treated like that file: it
    // can be replaced without the cache, so its place in the cache says nothing.
    const auto linked = root / "linked";
    const auto external = root / "external.dat";
    fs::create_directories(linked);
    std::ofstream(external) << "abc";
    fs::last_write_time(external, modified);
    fs::create_symlink(external, linked / "fixture.dat");
    expect(fingerprintSources({linked / "fixture.dat"}, {}, {}, linked) == key, "Cannot read a linked source");
    std::ofstream(root / "external.new") << "xyz";
    fs::last_write_time(root / "external.new", modified);
    fs::rename(root / "external.new", external);
    expect(fingerprintSources({linked / "fixture.dat"}, {}, {}, linked) != key,
           "A link to a replaced file elsewhere reused a stale digest");

    // The digest names a source as the caller does, so a renamed link to a
    // file in the cache gets the digest of its new name.
    std::ofstream(linked / "real.dat") << "abc";
    fs::last_write_time(linked / "real.dat", modified);
    fs::create_symlink("real.dat", linked / "CELL.001");
    const auto first = fingerprintSources({linked / "CELL.001"}, {}, {}, linked);
    fs::rename(linked / "CELL.001", linked / "CELL.002");
    const auto renamed = fingerprintSources({linked / "CELL.002"}, {}, {}, linked);
    fs::create_directories(root / "plain");
    std::ofstream(root / "plain" / "CELL.002") << "abc";
    expect(renamed != first && renamed == fingerprintSources({root / "plain" / "CELL.002"}, {}, {}),
           "A renamed link reused the digest of its earlier name");
}

void records(const fs::path& root) {
    const auto cache = root / "records";
    fs::create_directories(cache / "data");
    expect(cacheRecordPath(cache, cache / "data" / "cell.000") == "data/cell.000" &&
           resolveCacheRecordPath(cache, "data/cell.000") == cache / "data" / "cell.000",
           "A file in the cache was not recorded relative to it");
    expect(cacheRecordPath(cache, root / "elsewhere.000") == portablePathText(root / "elsewhere.000"),
           "A file elsewhere was not recorded absolutely");
    // Such a name would read as a Windows path, on any system.
    const auto drive = cache / "C:harbor.000";
    expect(cacheRecordPath(cache, drive) == portablePathText(drive) &&
           resolveCacheRecordPath(cache, cacheRecordPath(cache, drive)) == drive,
           "A name that reads as an absolute path was recorded relative to the cache");
    fs::create_directory_symlink(cache, root / "records-link");
    expect(cacheRecordPath(cache, root / "records-link" / "data" / "cell.000") == "data/cell.000",
           "A file named through another link to the cache was not recorded relative to it");
    // "child/.." after a link names the parent of the link's target.
    fs::create_directories(root / "records-targets" / "child");
    fs::create_directories(root / "records-targets" / "parented");
    fs::create_directory_symlink(root / "records-targets" / "child", root / "records-child");
    fs::create_directories(root / "parented");
    const auto parented = root / "records-child" / ".." / "parented";
    expect(cacheRecordPath(parented, root / "parented" / "LOCAL.000") ==
               portablePathText(root / "parented" / "LOCAL.000") &&
           cacheRecordPath(parented, root / "records-targets" / "parented" / "LOCAL.000") == "LOCAL.000" &&
           cacheRecordPath(parented, parented / "LOCAL.000") == "LOCAL.000",
           "A cache named through a link's parent was compared where the name reads, not where it leads");
}

void freshness(const fs::path& root) {
    using namespace std::chrono_literals;
    const auto source = root / "entry.dat";
    const RefreshStatus status{RefreshTime{200s}, RefreshTime{100s}, "offline"};
    writeRefreshStatus(source, status);
    const auto saved = readRefreshStatus(source);
    const RefreshPolicy policy{.maxAge = 1s, .retryAfter = 10s};
    expect(saved.failure == status.failure && saved.lastSuccess == status.lastSuccess &&
           !saved.due(policy, RefreshTime{209s}) && saved.due(policy, RefreshTime{210s}),
           "Refresh retry state did not survive publication");
}

} // namespace

int main() {
    try {
        Scratch scratch;
        publication(scratch.root);
        locks(scratch.root);
        fingerprints(scratch.root);
        records(scratch.root);
        freshness(scratch.root);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
