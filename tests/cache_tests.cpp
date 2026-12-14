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
        auto path = (fs::temp_directory_path() / "bbn-cache-XXXXXX").string();
        if (!mkdtemp(path.data())) throw std::runtime_error("Cannot create cache directory");
        root = path;
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

void publication(const fs::path& root) {
    const auto file = cache_paths::noaaCatalogue(root);
    expect(file == root / "noaa/catalog-v1.txt" && cache_paths::inventory(root) == root / "chart-inventory.sqlite" &&
           cache_paths::noaaArchive(root, "US5TESTA") == root / "noaa/US5TESTA.zip", "Cache layout changed");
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
    const auto key = encSourcesFingerprint({file}, {}, {}, root);
    expect(key == "4cce98f1c8fbdd4625b26d6de58a620ec93d690c815bb7a951673a2a4801d837",
           "The filename, size or content digest encoding changed");
    expect(isCacheDigest(key) && !isCacheDigest("a") && !isCacheDigest(std::string(64, 'A')),
           "Only lowercase SHA-256 keys should be accepted");
    expect(fs::is_directory(root / "fingerprints") && !fs::is_empty(root / "fingerprints"),
           "The source digest was not published");
    expect(encSourcesFingerprint({file}, {}, {}, root) == key &&
           encSourcesFingerprint({file}, {}, "edition", root) != key, "Source context was lost");
    const auto timestamp = fs::last_write_time(file);
    const auto replacement = root / "replacement";
    std::ofstream(replacement) << "xyz";
    fs::last_write_time(replacement, timestamp);
    fs::rename(replacement, file);
    expect(encSourcesFingerprint({file}, {}, {}, root) != key, "A replacement reused a stale digest");
}

void freshness(const fs::path& root) {
    using namespace std::chrono_literals;
    const auto source = cache_paths::noaaCatalogue(root);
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
        freshness(scratch.root);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
