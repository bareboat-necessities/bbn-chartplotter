#include "pack_fixture.hpp"
#include "cache/cache_lock.hpp"
#include "packs/session.hpp"
#include <optional>
namespace {
// The simulated server.
const Pack* served{};
json others = json::array(); // Offered beside the served pack.
std::function<void(std::string& piece, std::size_t volume, std::uint64_t position)> disturb;
bool refuseRange{};
std::uint64_t transferred{};
int requests{}, resumes{}, catalogues{};

std::string run(std::vector<std::string> args, bool success = true, const std::atomic_bool* cancel = nullptr) {
    std::ostringstream out;
    const int status = chart_api::packs::run(args, out, cancel);
    expect((status == 0) == success, "Unexpected result of " + args.front() + ": " + out.str());
    return out.str();
}
fs::path installed(const fs::path& root, const Pack& expected) {
    return root / pack / expected.manifest.at("revision").get<std::string>();
}
void expectTree(const fs::path& root, const Pack& expected, const Files& files) {
    const auto tree = installed(root, expected);
    std::size_t count{};
    for (const auto& item : fs::recursive_directory_iterator(tree)) count += item.is_regular_file();
    expect(count == files.size() + 1, "Unexpected files in the installed pack");
    for (const auto& [name, body] : files) expect(readFile(tree / name) == body, "Changed contents of " + name);
    for (const auto& item : fs::directory_iterator(root / pack))
        expect(item.path().extension() != ".part" && !item.path().filename().string().starts_with(".stage"),
               "Leftover " + item.path().string());
    run({"--verify-packs", "--offline"});
}
void expectAbsent(const fs::path& root, const Pack& rejected) {
    expect(!fs::exists(installed(root, rejected)), "Rejected pack left an installed revision");
    expect(run({"--list-installed-packs", "--json", "--offline"}).find("\"packs\":[]") != std::string::npos,
           "Rejected pack was activated");
}

} // namespace

namespace chart {
void fetchHttps(const std::string& url, const fs::path& path, std::uint64_t limit, std::stop_token, long,
                const char*) {
    expect(url == std::string(origin) + "catalog-v5/catalog.json", "Unexpected catalogue address");
    ++catalogues;
    auto packs = others;
    packs.push_back(served->manifest);
    const auto text = json{{"version", chart::packVersion}, {"packs", packs}}.dump();
    expect(text.size() < limit, "Oversize catalogue");
    writeFile(path, text);
}
void fetchHttps(const std::string& url, const fs::path& path, std::uint64_t limit, std::stop_token stop,
                const HttpFetchOptions& options, HttpFetchResult& result) {
    // The fixture injects one fault at a time. The transport integration test
    // exercises real concurrent requests without serializing them.
    static std::mutex server;
    std::lock_guard lock(server);
    if (stop.stop_requested()) throw DownloadCanceled();
    ++requests;
    if (options.resumeFrom) ++resumes;
    if (options.resumeFrom && std::exchange(refuseRange, false)) {
        result.rangeRefused = true;
        throw RetryableDownloadError("Range refused");
    }
    expect(url.starts_with(std::string(origin) + std::string(pack) + "-v5-"), "Unexpected volume address");
    const auto index = static_cast<std::size_t>(std::stoi(url.substr(url.size() - 3))) - 1;
    const auto& volume = served->volumes.at(index);
    expect(limit == volume.size() && options.resumeFrom < volume.size(), "Unexpected range");
    std::ofstream output(path, std::ios::binary | (options.resumeFrom ? std::ios::app : std::ios::trunc));
    for (auto at = static_cast<std::size_t>(options.resumeFrom); at < volume.size();) {
        if (stop.stop_requested()) throw DownloadCanceled();
        auto piece = volume.substr(at, 16 * 1024);
        if (disturb) disturb(piece, index, at);
        output.write(piece.data(), static_cast<std::streamsize>(piece.size()));
        output.flush();
        options.onWrite(piece.data(), piece.size());
        at += piece.size();
        transferred += piece.size();
    }
}
} // namespace chart

int main() {
    auto pattern = (fs::temp_directory_path() / "chart_api-pack-install-XXXXXX").string();
    if (!chart::platform::mkdtemp(pattern.data())) return 1;
    const fs::path work(pattern);
    int status = 0;
    try {
        const auto tides = database(work / "fixture.sqlite");
        // Bodies that end on, before and after the 1 MiB blocks of the decoder.
        Files files{{"hydro/hydro.sqlite", tides}, {"LICENSES/empty.txt", ""}, {"LICENSES/note.txt", "note"},
                    {"large/a.bin", noise((3 << 20) + 17, 1)}, {"large/b.bin", noise(1 << 20, 2)},
                    {"text.txt", std::string(2 << 20, 'x')}};
        for (int i = 0; i < 300; ++i)
            files.emplace("cells/" + std::to_string(i % 20) + "/" + std::to_string(i) + ".bin", noise(i * 7, i));
        const Pack good("r1", files);
        expect(good.volumes.size() > 3, "Fixture needs several volumes");
        const auto usb = work / "usb";

        int number{};
        const auto fresh = [&] {
            const auto root = work / ("packs-" + std::to_string(++number));
            chart_api::packs::configure(root, nullptr);
            requests = resumes = 0;
            transferred = 0;
            disturb = {};
            refuseRange = false;
            return root;
        };
        const auto install = [&](const Pack& candidate, bool success) {
            const auto path = candidate.save(usb);
            const auto root = fresh();
            const auto log = run({"--offline", "--install-pack", path.string()}, success);
            if (!success) expectAbsent(root, candidate);
            return std::pair(root, log);
        };
        const auto rejected = [&](const Pack& candidate, std::string_view reason) {
            const auto log = install(candidate, false).second;
            expect(log.find(reason) != std::string::npos, "Expected '" + std::string(reason) + "' in: " + log);
        };

        // A chart session may open the registry while the first task creates it.
        for (int i = 0; i < 50; ++i) {
            const auto root = fresh();
            std::exception_ptr failed;
            std::jthread session([&, mounts = chart::currentPacks()](std::stop_token stop) {
                const chart::PackScope scope(mounts);
                try {
                    while (!stop.stop_requested()) chart::setPackRoot(root);
                } catch (...) {
                    failed = std::current_exception();
                }
            });
            run({"--list-installed-packs", "--offline"});
            session.request_stop();
            session.join();
            if (failed) std::rethrow_exception(failed);
        }
        {
            const auto root = fresh();
            fs::create_directories(root);
            writeFile(root / "registry.sqlite", ""); // Opened by a process that ended before it wrote.
            chart::setPackRoot(root);
            expect(chart::packRoots().empty(), "An empty registry has no packs");
        }

        expectTree(install(good, true).first, good, files);
        // The frame ends at a full decoded block. The last file crosses
        // both a volume boundary and the 8 MiB writeback threshold.
        {
            Files exact{{"hydro/hydro.sqlite", tides}, {"z.bin", ""}};
            exact["z.bin"] = noise((10 << 20) - records(exact).size(), 3);
            expect(records(exact).size() == 10 << 20, "Fixture size");
            const Pack aligned("r1", exact, 6 << 20);
            expectTree(install(aligned, true).first, aligned, exact);
        }

        // A late failure in any shard must stop activation, including
        // .sqlite3 files queued after the first few workers started.
        {
            Files shards{{"hydro/hydro.sqlite", tides}};
            for (int i = 0; i < 4; ++i)
                shards.emplace("parts/" + std::to_string(i) + ".sqlite", tides);
            shards.emplace("parts/last.sqlite3", tides);
            const Pack valid("r1", shards, 5 << 20);
            expectTree(install(valid, true).first, valid, shards);
            shards.at("parts/last.sqlite3")[0] = 'X';
            rejected(Pack("r1", shards, 5 << 20), "Invalid SQLite header");
        }

        const auto stream = records(files);
        const auto frame = compress(stream);
        {
            auto damaged = good;
            damaged.volumes[1][1000] ^= 1;
            install(damaged, false);
            damaged = good;
            damaged.volumes[2].pop_back();
            rejected(damaged, "Wrong volume size");
            damaged = good;
            damaged.manifest["content_sha256"] = std::string(64, '0');
            rejected(damaged, "Incomplete or damaged pack");
        }
        rejected(Pack("r1", files, stream, frame.substr(0, frame.size() - 5), 700'001), "Truncated compressed frame");
        rejected(Pack("r1", files, stream, frame + "x", 700'001), "Trailing compressed bytes");
        {
            const auto shorter = std::string_view(stream).substr(0, stream.size() - 1);
            rejected(Pack("r1", files, shorter, compress(shorter), 700'001), "Incomplete or damaged pack");
            Files twice = files;
            twice.emplace("same.txt", "1");
            auto doubled = stream + records({{"same.txt", "1"}}).substr(8);
            doubled += records({{"same.txt", ""}}).substr(8);
            twice.emplace("same.txt ", ""); // counted, never written
            rejected(Pack("r1", twice, doubled, compress(doubled), 700'001), "Duplicate entry");
            Files unsafe = files;
            unsafe.emplace("../escape.txt", "1");
            rejected(Pack("r1", unsafe), "Unsafe pack filename");
            expect(!fs::exists(work / "escape.txt"), "File outside the staging directory");
        }
        {
            // Correct checksums do not excuse a damaged database.
            Files broken = files;
            auto& body = broken["hydro/hydro.sqlite"];
            std::memset(body.data() + body.size() / 4096 / 2 * 4096, 0xff, 4096);
            install(Pack("r1", broken), false);
        }

        served = &good;
        const std::vector<std::string> download{"--download-pack", std::string(pack)};
        std::uint64_t total{};
        for (const auto& volume : good.volumes) total += volume.size();

        auto root = fresh();
        run(download);
        expect(requests == static_cast<int>(good.volumes.size()) && transferred == total, "Unexpected transfers");
        expectTree(root, good, files);

        // Repeated content-addressed volumes must never be concurrently
        // written to the same path. Inconsistent lengths are invalid.
        {
            root = fresh();
            auto repeated = good;
            auto& parts = repeated.manifest["volumes"];
            auto extra = parts.front();
            std::ostringstream name;
            name << pack << ".bbnpak." << std::setw(3) << std::setfill('0') << (parts.size() + 1);
            extra["name"] = name.str();
            parts.push_back(extra);
            const auto compressed = total + good.volumes.front().size();
            repeated.manifest["compressed_size"] = compressed;
            served = &repeated;
            const std::vector<std::string> plan{"--download-pack", std::string(pack), "--dry-run"};
            expect(run(plan).find("download " + std::to_string(total) + ",") != std::string::npos,
                   "Repeated volume counted twice");
            repeated.manifest["compressed_size"] = compressed + 1;
            parts.back()["size"] = good.volumes.front().size() + 1;
            expect(run(plan, false).find("Inconsistent sizes") != std::string::npos && !requests,
                   "Ambiguous volume lengths passed planning");
            served = &good;
        }

        // Catalogue, preview and progress count the same remaining bytes.
        // Interrupt the serialized extraction after the volumes were checked.
        {
            using namespace chart_api::chart;
            root = fresh();
            chart_api::packs::Session session{root, nullptr, {}};
            const auto prefix = good.volumes[0].substr(0, 1536);
            fs::create_directories(root / pack);
            writeFile(root / pack / (sha256(good.volumes[0]) + ".part"), prefix);
            PackRequest request;
            request.action = PackAction::available;
            const auto catalog = chart_api::packs::manage(session, request, false, {}, {});
            const auto left = total - prefix.size();
            expect(catalog.packs.at(0).remainingBytes == left, "Catalogue ignored a partial download");
            const auto reads = catalogues;
            request.catalogue = catalog.catalogue;
            request.action = PackAction::install;
            request.ids = {std::string(pack), std::string(pack)};
            request.preview = true;
            const auto plan = chart_api::packs::manage(session, request, false, {}, {});
            expect(plan.packs.size() == 1 && plan.packs.front().remainingBytes == left &&
                       plan.downloadBytes == left && plan.temporaryBytes == left && !requests,
                   "Preview disagrees with catalogue");
            expect(plan.catalogue && plan.catalogue == catalog.catalogue && catalogues == reads,
                   "Preview fetched another catalogue");
            try {
                chart_api::packs::manage(session, request, true, {}, {});
                throw std::runtime_error("Offline preview accepted an online catalogue");
            } catch (const std::exception& error) {
                expect(std::string(error.what()).find("unavailable in offline mode") != std::string::npos,
                       "Offline install used a saved catalogue");
            }
            request.preview = false;
            std::stop_source stop;
            std::vector<PackInstallProgress> events;
            request.onProgress = [&](const auto& event) {
                events.push_back(event); // The contract serializes callbacks.
                if (event.stage == PackInstallStage::extracting) stop.request_stop();
            };
            try {
                chart_api::packs::manage(session, request, false, stop.get_token(), {});
                throw std::runtime_error("Unpacking ignored cancellation");
            } catch (const chart::DownloadCanceled&) {}
            bool waited = false, active = false;
            for (const auto& event : events) {
                expect(event.bytesDownloaded <= event.bytesToDownload && event.activeTransfers <= 4,
                       "Invalid multipart progress");
                if (event.activeTransfers) active = true;
                if (event.stage == PackInstallStage::waitingForInstall)
                    waited = true;
                if (event.stage == PackInstallStage::extracting)
                    expect(!event.activeTransfers && event.bytesDownloaded == left && event.bytesToDownload == left,
                           "Unpacking did not report the verified transfer");
            }
            // The only pack is unpacked from its first bytes on.
            expect(active && !waited && events.back().stage == PackInstallStage::cancelled &&
                       !fs::exists(root / pack / ".stage-r1"), "Incomplete cancellation");
            expectAbsent(root, good);
            events.clear();
            chart_api::packs::manage(session, request, false, {}, {});
            request.onProgress = {};
            auto saw = [&](PackInstallStage stage) {
                return std::ranges::any_of(events, [&](const auto& event) { return event.stage == stage; });
            };
            expect(saw(PackInstallStage::checkingSaved) && saw(PackInstallStage::saving) &&
                   events.back().stage == PackInstallStage::installed, "Missing cached file or disk progress");
            expect(transferred == left && catalogues == reads, "Retry downloaded a verified archive or catalogue");
            expectTree(root, good, files);
            request.preview = true;
            const auto current = chart_api::packs::manage(session, request, false, {}, {});
            expect(current.packs.at(0).installedRevision == "r1" && !current.downloadBytes &&
                       !current.temporaryBytes && !current.installationBytes, "Current pack counted twice");

            const auto leftover = root / pack / (sha256(good.volumes[0]) + ".part");
            writeFile(leftover, good.volumes[0]);
            chart_api::packs::manage(session, request, false, {}, {});
            expect(fs::exists(leftover), "Preview removed a volume");
            request.preview = false;
            chart_api::packs::manage(session, request, false, {}, {});
            expect(!fs::exists(leftover) && transferred == left, "Current retry did not reclaim archives");

            // A transaction failure must leave the previous revision active.
            const Pack replacement("r2", files);
            served = &replacement;
            auto change = [&](const char* sql) {
                const auto dbPath = (root / "registry.sqlite").u8string();
                const auto db = sqlite::open(reinterpret_cast<const char*>(dbPath.c_str()), SQLITE_OPEN_READWRITE);
                sqlite::execute(db.get(), sql);
            };
            change("CREATE TRIGGER reject BEFORE INSERT ON active BEGIN SELECT RAISE(ABORT,'test failure'); END;");
            expect(run(download, false).find("test failure") != std::string::npos, "Registration did not fail");
            expect(run({"--list-installed-packs", "--offline"}).find("r1") != std::string::npos,
                   "Failed registration lost the old revision");
            run({"--verify-packs", "--offline"});
            change("DROP TRIGGER reject");
            const auto before = transferred;
            run(download);
            expect(transferred == before, "Registration retry repeated transfer");
            expectTree(root, replacement, files);
            served = &good;
            try {
                chart_api::packs::manage(session, request, false, {}, {});
                throw std::runtime_error("Stale review replaced the newer installation");
            } catch (const std::exception& error) {
                expect(std::string(error.what()).find("Installed revision changed") != std::string::npos,
                       "Stale review did not detect intervening activation");
            }
            expect(run({"--list-installed-packs", "--offline"}).find("r2") != std::string::npos,
                   "Stale review lost the active revision");
        }

        // A broken connection resumes without repeating or skipping bytes.
        root = fresh();
        disturb = [broken = false](std::string&, std::size_t volume, std::uint64_t at) mutable {
            if (volume == 1 && at > 300'000 && !std::exchange(broken, true))
                throw chart::RetryableDownloadError("Interrupted");
        };
        run(download);
        expect(resumes == 1 && transferred == total, "Interrupted volume was not resumed");
        expectTree(root, good, files);

        // Extraction starts before the last volume arrives.
        {
            root = fresh();
            bool seen = false;
            disturb = [&](std::string&, std::size_t volume, std::uint64_t) {
                if (volume + 1 != good.volumes.size() || std::exchange(seen, true)) return;
                const auto file = root / pack / ".stage-r1" / "cells/0/20.bin";
                for (int i = 0; i < 1000 && !fs::exists(file); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                expect(fs::exists(file), "Nothing was unpacked during the download");
            };
            chart_api::packs::Session session{root, nullptr, {}};
            session.transferLimit = 1; // Volumes arrive in order.
            chart_api::chart::PackRequest request;
            request.action = chart_api::chart::PackAction::install;
            request.ids = {std::string(pack)};
            chart_api::packs::manage(session, request, false, {}, {});
            expect(seen, "Last volume was not transferred");
            expectTree(root, good, files);
        }

        // A database that fails its check during the download is not installed.
        {
            Files broken = files;
            auto& body = broken["hydro/hydro.sqlite"];
            std::memset(body.data() + body.size() / 4096 / 2 * 4096, 0xff, 4096);
            const Pack bad("r1", broken);
            served = &bad;
            root = fresh();
            run(download, false);
            expectAbsent(root, bad);
            expect(!fs::exists(root / pack / ".stage-r1"), "Leftover damaged extraction");
            served = &good;
        }

        // Damaged bytes may reach the extractor before the volume is checked.
        // Their files are discarded, and only that volume is transferred again.
        root = fresh();
        disturb = [damaged = false](std::string& piece, std::size_t volume, std::uint64_t at) mutable {
            if (volume == 1 && at > 300'000 && !std::exchange(damaged, true)) piece[0] ^= 1;
        };
        run(download);
        expect(!resumes && transferred == total + good.volumes[1].size(), "Damaged volume was not repeated once");
        expectTree(root, good, files);

        // A refused range discards the unverified prefix.
        root = fresh();
        refuseRange = true;
        disturb = [broken = false](std::string& piece, std::size_t volume, std::uint64_t at) mutable {
            if (volume != 1 || broken) return;
            if (at > 200'000) piece[0] ^= 1;
            if (at < 300'000) return;
            broken = true;
            throw chart::RetryableDownloadError("Interrupted");
        };
        run(download);
        expect(resumes == 1 && !refuseRange, "Range was not refused once");
        expectTree(root, good, files);

        // Volumes with valid checksums cannot hide a damaged frame. No bytes repeat.
        {
            auto wrong = frame;
            wrong[wrong.size() / 2] ^= 1;
            const Pack bad("r1", files, stream, wrong, 700'001);
            served = &bad;
            root = fresh();
            run(download, false);
            expect(!resumes && transferred <= total, "Damaged pack was downloaded again");
            expectAbsent(root, bad);
            served = &good;
        }

        // Pausing keeps the partial volumes for the next run.
        root = fresh();
        std::atomic_bool cancel{};
        disturb = [&](std::string&, std::size_t volume, std::uint64_t at) {
            if (volume != 2 || at < 300'000 || cancel.exchange(true)) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        };
        run(download, false, &cancel);
        const auto before = transferred;
        expect(before < total, "Download ignored the pause");
        expectAbsent(root, good);
        disturb = {};
        run(download);
        expect(resumes == 1 && transferred == total, "Resumed download repeated bytes");
        expectTree(root, good, files);

        // A pause while the files are saved keeps the finished extraction.
        root = fresh();
        {
            struct : std::stringbuf {
                std::atomic_bool cancel{};
                int sync() override {
                    if (!cancel && str().find("Saving ") != std::string::npos) {
                        cancel = true;
                        std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    }
                    return 0;
                }
            } log;
            std::ostream out(&log);
            expect(chart_api::packs::run(download, out, &log.cancel) != 0 && log.cancel, "Pause while saving was ignored");
            expect(run({"--list-installed-packs", "--json", "--offline"}).find("\"packs\":[]") != std::string::npos,
                   "Paused pack was activated");
        }
        run(download);
        expect(requests == static_cast<int>(good.volumes.size()) && transferred == total,
               "Pack paused while saving was downloaded again");
        expectTree(root, good, files);

        // Older packs cannot be installed. Previously installed copies are
        // not drawn, but can be listed, updated and removed.
        {
            auto old = good;
            for (int v : {1,2,3,4,6}) {
                old.manifest["version"] = v;
                rejected(old, "has version " + std::to_string(v) + ", but this release reads version 5");
            }
            const Pack next("r2", files);
            const auto downgraded = [&] {
                served = &good;
                root = fresh();
                run(download);
                expect(chart::packRoots().size() == 1, "Installed pack is not in use");
                const auto name = (root / "registry.sqlite").u8string();
                const auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()), SQLITE_OPEN_READWRITE);
                sqlite::execute(db.get(), "UPDATE active SET manifest=json_set(manifest,'$.version',2)");
                chart_api::packs::configure(root, nullptr);
                expect(chart::packRoots().empty(), "Outdated pack is still in use");
            };
            downgraded();
            const auto listed = json::parse(run({"--list-installed-packs", "--json", "--offline"})).at("packs");
            expect(listed.size() == 1 && listed[0].at("outdated") == true && listed[0].at("installed_revision") == "r1",
                   "Outdated pack is not reported");
            expect(run({"--verify-packs", "--offline"}).find("Skipped outdated") != std::string::npos,
                   "Outdated pack was verified");
            run({"--verify-pack", std::string(pack), "--offline"}, false);
            served = &next;
            run({"--update-packs"});
            expect(chart::packRoots() == std::vector{fs::canonical(installed(root, next))}, "Updated pack is not in use");
            expectTree(root, next, files);
            run({"--prune-packs"});
            expect(!fs::exists(installed(root, good)), "Outdated files were not pruned");
            downgraded();
            run({"--remove-pack", std::string(pack), "--offline"});
            expectAbsent(root, good);
        }

        // An installed pack moves on to the published revision.
        {
            const Pack next("r2", files);
            const auto id = std::string(pack);
            const auto command = [](std::vector<std::string> args) {
                std::ostringstream out;
                const int status = chart_api::packs::run(args, out, nullptr, {.agree = {}, .viewer = "viewer-command"});
                expect(status == 0, "Failed: " + args.front() + ": " + out.str());
                return out.str();
            };
            const auto has = [](const std::string& text, std::string_view part) {
                expect(text.find(part) != std::string::npos, "Expected '" + std::string(part) + "' in: " + text);
            };
            const auto change = [&](const std::string& sql) {
                const auto name = (root / "registry.sqlite").u8string();
                const auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()), SQLITE_OPEN_READWRITE);
                sqlite::execute(db.get(), sql.c_str());
            };
            served = &good;
            root = fresh();
            has(command({"--check-pack-updates"}), "No packs are installed");
            run(download);
            has(command({"--check-pack-updates"}), "No updates for the installed packs");
            expect(run({"--check-pack-updates", "--json"}).starts_with("{"), "The check is not plain JSON");

            // Neither a pack that is no longer published nor expired
            // predictions hold back the updates of the other packs.
            change("INSERT INTO active SELECT 'withdrawn',revision,"
                   "json_set(manifest,'$.id','withdrawn','$.version',4) FROM active");
            served = &next;
            const auto offers = command({"--check-pack-updates"});
            has(offers, "tides-currents  Fixture  r2");
            has(offers, "installed r1");
            has(offers, "withdrawn  is no longer published");
            has(offers, "viewer-command --update-packs");
            const auto refusal = run({"--update-pack", "withdrawn"}, false);
            has(refusal, "withdrawn is no longer published. The installed revision stays in use");
            const auto log = command({"--update-packs"});
            has(log, "Skipped withdrawn, it is no longer published");
            has(log, "Replaced revisions still take " + std::to_string(good.manifest.at("installed_size").get<std::uint64_t>()));
            has(log, "viewer-command --prune-packs");
            expect(fs::exists(installed(root, good)), "The command line deleted files of a running viewer");
            run({"--prune-packs"});
            expect(!fs::exists(installed(root, good)), "Replaced files were not pruned");
            expect(run({"--list-installed-packs", "--offline"}).find("withdrawn") != std::string::npos,
                   "Lost a pack that is no longer published");
            change("DELETE FROM active WHERE id='withdrawn'");
            expectTree(root, next, files);
            auto stale = next;
            stale.manifest["revision"] = "r3";
            stale.manifest["valid_from"] = 1;
            stale.manifest["expires"] = 2;
            served = &stale;
            has(command({"--update-packs"}), "Skipped tides-currents, the offered predictions expired");
            has(command({"--check-pack-updates"}), "No updates for the installed packs");
            has(run({"--update-pack", id}, false), "Refusing expired predictions");

            // The viewer reviews a published revision, installs that one and
            // deletes what it replaced, unless a chart still reads it.
            for (const bool reading : {false, true}) {
                served = &good;
                root = fresh();
                run(download);
                std::optional<chart::CacheLock> reader;
                if (reading) reader.emplace(root / pack / "r1.lease", std::stop_token{}, LOCK_SH | LOCK_NB);
                served = &next;
                chart_api::packs::Session session{root, nullptr, {}};
                chart_api::chart::PackRequest update;
                update.action = chart_api::chart::PackAction::available;
                const auto offer = chart_api::packs::manage(session, update, false, {}, {});
                expect(offer.packs.size() == 1 && offer.packs[0].installedRevision == "r1" &&
                       offer.packs[0].revision == "r2", "The update is not offered");
                update.action = chart_api::chart::PackAction::install;
                update.ids = {id};
                update.catalogue = offer.catalogue;
                update.preview = update.pruneReplaced = true;
                expect(chart_api::packs::manage(session, update, false, {}, {}).downloadBytes ==
                           next.manifest.at("compressed_size").get<std::uint64_t>() && fs::exists(installed(root, good)),
                       "The review of an update changed the disk");
                update.preview = false;
                expect(chart_api::packs::manage(session, update, false, {}, {}).activated == std::vector{id},
                       "The update was not activated");
                expect(fs::exists(installed(root, good)) == reading, "Wrong cleanup after an update");
                expectTree(root, next, files);
                reader.reset();
                run({"--prune-packs"});
                expect(!fs::exists(installed(root, good)), "A released revision was not pruned");
            }
            served = &good;
        }

        // Every way of naming the pack downloads it, and the result says so.
        for (const auto& command : {std::vector<std::string>{"--download-pack=" + std::string(pack)},
                                    std::vector<std::string>{"--with-tides-currents"}}) {
            served = &good;
            root = fresh();
            std::ostringstream out;
            expect(chart_api::packs::run(command, out, nullptr, {.agree = {}, .viewer = "viewer-command"}) == 0,
                   "Failed: " + command.front() + ": " + out.str());
            expect(out.str().find("viewer-command\n") != std::string::npos &&
                   out.str().find("Ctrl+T") != std::string::npos, "No help with viewing: " + out.str());
            expectTree(root, good, files);
            expect(run(command).find("Everything is installed") != std::string::npos, "Silent repeated download");
        }
        const auto refused = [&](std::vector<std::string> args, std::string_view reason) {
            const auto log = run(std::move(args), false);
            expect(log.find(reason) != std::string::npos, "Expected '" + std::string(reason) + "' in: " + log);
        };
        root = fresh();
        refused({"--download-pack", "tides"}, "Did you mean tides-currents?");
        refused({"--download-pack", "atlantis", "--with-3d"}, "Unknown pack atlantis. --list-packs");
        refused({"--download-pack-region", "atlantis"}, "Unknown region atlantis");
        refused({"--with-3d"}, "No installed pack has 3D relief");
        refused({"--with-tides-currents", "--view=1,2,3,4"}, "do not open the viewer");
        expectAbsent(root, good);

        // A provider that cannot be reached does not hold back the other packs.
        {
            auto raster = good.manifest;
            raster.update({{"id", "brazil-raster"}, {"provider", "brazil"}, {"type", "virtual"},
                {"operation", "brazil-raster"}, {"region", "brazil"}, {"collection", "brazil"},
                {"indexed_ids", {"brasil:1"}}, {"indexed_sheets", 1}, {"indexed_footprints", 1},
                {"installed_size", 0}, {"file_count", 0}, {"compressed_size", 0}, {"volumes", json::array()}});
            others = json::array({raster});
            root = fresh();
            chart_api::packs::configure(root, [](const std::string&, const fs::path&, std::ostream&, std::stop_token) {
                throw std::runtime_error("Provider unreachable");
            });
            refused({"--download-pack", "brazil-raster", "--with-tides-currents"},
                    "Not installed: brazil-raster (Provider unreachable)");
            expectTree(root, good, files);
            others = json::array();
        }

        // A valid chart under a companion filename is not the required basemap.
        {
            root = fresh();
            chart_api::packs::Session session{root, nullptr, {}};
            const auto chart = good.save(usb);
            const auto base = usb / "world-shapes.manifest.json";
            fs::copy_file(chart, base);
            chart_api::chart::PackRequest media;
            media.action = chart_api::chart::PackAction::installMedia;
            media.media = {chart};
            media.shapes = media.matchingTerrain = media.preview = true;
            try {
                chart_api::packs::manage(session, media, true, {}, {});
                throw std::runtime_error("Wrong companion accepted");
            } catch (const std::runtime_error& error) {
                expect(std::string(error.what()).find("Incorrect companion pack") != std::string::npos,
                       "Missing companion identity check");
            }
            fs::remove(base);
            media.catalogue = chart_api::packs::manage(session, media, true, {}, {}).catalogue;
            expect(media.catalogue != nullptr, "Missing media review");
            media.preview = false;
            Pack("r2", files).save(usb);
            try {
                chart_api::packs::manage(session, media, true, {}, {});
                throw std::runtime_error("Changed files installed without review");
            } catch (const std::runtime_error& error) {
                expect(std::string(error.what()).find("Chart files changed") != std::string::npos,
                       "Media revision change was not detected");
            }
            expectAbsent(root, good);
        }

        // Nothing is transferred before the NOAA agreement is accepted.
        {
            auto noaa = good;
            noaa.manifest["sources"]["noaa"] = {{"terms_url", chart_api::packs::noaaAgreementUrl},
                                                {"terms_sha256", chart_api::packs::noaaAgreementSha256}};
            // The shared symbol bundle can be on separate media. Do not try to
            // prepare it until the user has accepted the whole batch.
            const auto symbols = work / "symbols";
            fs::create_directories(symbols);
            writeFile(symbols / "Signed101_PC_2.1.0.zip", "fixture");
            noaa.save(usb);
            root = fresh();
            std::vector<fs::path> checks;
            chart_api::packs::Session session{root, nullptr, [&](const fs::path& source, bool offline, std::stop_token) {
                expect(offline, "Unexpected network access while checking symbols");
                checks.push_back(source);
            }};
            chart_api::chart::PackRequest media;
            media.action = chart_api::chart::PackAction::installMedia;
            media.media = {usb, symbols};
            media.ensurePortrayal = true;
            media.preview = true;
            const auto preview = chart_api::packs::manage(session, media, true, {}, {});
            expect(preview.packs.size() == 1 && preview.packs.front().id == pack &&
                   preview.packs.front().remainingBytes == 0 && !preview.downloadBytes,
                   "USB review must identify the selected pack without downloading it");
            expect(preview.requiresNoaaAgreement && checks.empty(),
                   "Preview should report consent without preparing symbols");
            media.preview = false;
            media.catalogue = preview.catalogue;
            try {
                chart_api::packs::manage(session, media, true, {}, {});
                throw std::runtime_error("USB installation skipped consent");
            } catch (const std::invalid_argument& error) {
                expect(chart_api::packs::noaaAgreement == error.what(), "Expected NOAA agreement");
            }
            expect(checks.empty(), "Prepared symbols before consent");
            expectAbsent(root, noaa);
            media.acceptNoaaAgreement = true;
            chart_api::packs::manage(session, media, true, {}, {});
            expect(checks == std::vector<fs::path>{symbols}, "Did not select the supplied symbol bundle");
            expectTree(root, noaa, files);
            chart_api::packs::manage(session, media, true, {}, {});
            expect(checks.size() == 2 && checks.back() == symbols, "Skipped symbols on an already current install");
            media.action = chart_api::chart::PackAction::verify;
            media.media.clear();
            media.allInstalled = true;
            chart_api::packs::manage(session, media, false, {}, {});
            expect(checks.size() == 3 && checks.back().empty(), "Verification did not check cached symbols");

            served = &noaa;
            root = fresh();
            int questions{};
            const auto answer = [&](std::vector<std::string> args, bool agree, int expected) {
                std::ostringstream out;
                const chart_api::packs::Console console{.agree = [&] { ++questions; return agree; }, .viewer = {}};
                expect(chart_api::packs::run(args, out, nullptr, console) == expected, "Unexpected answer: " + out.str());
                return out.str();
            };
            const auto declined = answer(download, false, chart_api::packs::agreementRequired);
            expect(declined.find("NOAA charts: " + std::string(pack)) != std::string::npos &&
                   declined.ends_with("--accept-noaa-enc\n"), "Unclear refusal: " + declined);
            std::ostringstream unattended;
            expect(chart_api::packs::run(download, unattended) == chart_api::packs::agreementRequired, "Agreement was skipped");
            expect(questions == 1 && !requests, "Downloaded without the agreement");
            expectAbsent(root, noaa);
            answer(download, true, 0);
            expect(questions == 2, "The agreement was not asked for");
            expectTree(root, noaa, files);
            root = fresh();
            auto accepted = download;
            accepted.emplace_back("--accept-noaa-enc");
            answer(accepted, false, 0);
            expect(questions == 2, "Asked again after acceptance");
            expectTree(root, noaa, files);
        }

        std::cout << "Pack installation, damage, interruption, pause and update passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        status = 1;
    }
    std::error_code ignored;
    chart_api::packs::configure({}, nullptr);
    fs::remove_all(work, ignored);
    return status;
}
