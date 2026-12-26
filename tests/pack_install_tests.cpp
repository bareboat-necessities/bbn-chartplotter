// Copyright (c) 2026 Mikhail Grushinskiy
// Installs small generated packs from a directory and through a simulated
// transfer that breaks off, damages bytes or is paused.
#include "charts/pack_roots.hpp"
#include "downloader/http_fetch.hpp"
#include "packs/manager.hpp"
#include "packs/noaa_agreement.hpp"
#include "packs/unpack.hpp"
#include "platform/files.hpp"
#include "sqlite/sqlite.hpp"

#include <nlohmann/json.hpp>
#include <zstd.h>

#include <atomic>
#include <cstring>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
using nlohmann::json;
using Files = std::map<std::string, std::string>;

namespace {

constexpr std::string_view pack = "tides-currents";
constexpr std::string_view origin = "https://github.com/bareboat-necessities/bbn-charts-packs/releases/download/";

void expect(bool ok, const std::string& message) {
    if (!ok) throw std::runtime_error(message);
}
std::string readFile(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    expect(bool(input), "Cannot open " + path.string());
    return {std::istreambuf_iterator<char>(input), {}};
}
void writeFile(const fs::path& path, std::string_view text) {
    std::ofstream output(path, std::ios::binary);
    output.write(text.data(), static_cast<std::streamsize>(text.size()));
    expect(bool(output), "Cannot write " + path.string());
}
std::string sha256(std::string_view text) {
    bbn::packs::Hash hash;
    hash.add(text.data(), text.size());
    return hash.finish();
}
// Incompressible, so that the volumes are about as long as the files.
std::string noise(std::size_t size, std::uint64_t state) {
    std::string text(size, '\0');
    for (auto& ch : text) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        ch = static_cast<char>(state >> 56);
    }
    return text;
}
std::string database(const fs::path& path) {
    fs::remove(path);
    {
        const auto text = path.u8string();
        const auto db = sqlite::open(reinterpret_cast<const char*>(text.c_str()),
                                     SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        sqlite::execute(db.get(), R"(
            PRAGMA page_size=4096;
            CREATE TABLE sample(id INTEGER PRIMARY KEY, name TEXT UNIQUE, data BLOB);
            WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i+1 FROM n WHERE i<400)
            INSERT INTO sample SELECT i, 'station ' || i, randomblob(i % 7 * 1500) FROM n;
        )");
    }
    return readFile(path);
}
std::string records(const Files& files) {
    std::string text("BBNPAK1\0", 8);
    for (const auto& [name, body] : files) {
        const auto length = static_cast<std::uint32_t>(name.size());
        const std::uint64_t size = body.size();
        text.append(reinterpret_cast<const char*>(&length), sizeof(length));
        text.append(reinterpret_cast<const char*>(&size), sizeof(size));
        text += name;
        text += body;
    }
    return text;
}
std::string compress(std::string_view text) {
    std::string output(ZSTD_compressBound(text.size()), '\0');
    const auto size = ZSTD_compress(output.data(), output.size(), text.data(), text.size(), 3);
    expect(!ZSTD_isError(size), "Compression failed");
    output.resize(size);
    return output;
}

struct Pack {
    json manifest;
    std::vector<std::string> volumes;

    // Volume boundaries cut through headers, names and file contents.
    Pack(std::string_view revision, const Files& files, std::string_view stream, std::string_view frame,
         std::size_t volumeSize) {
        std::uint64_t installed{};
        for (const auto& [name, body] : files) installed += body.size();
        auto parts = json::array();
        for (std::size_t at = 0; at < frame.size(); at += volumeSize) {
            volumes.emplace_back(frame.substr(at, volumeSize));
            std::ostringstream name;
            name << pack << ".bbnpak." << std::setfill('0') << std::setw(3) << volumes.size();
            parts.push_back({{"name", name.str()}, {"size", volumes.back().size()}, {"sha256", sha256(volumes.back())}});
        }
        manifest = {{"id", pack}, {"name", "Fixture"}, {"revision", revision}, {"type", "hydro"},
            {"provider", "hydro"}, {"region", "world"}, {"collection", "world"}, {"format", "bbn-pack"},
            {"version", chart::packVersion}, {"portable", true}, {"byte_order", "little"}, {"feature_shards", 4}, {"depth_shades", 4},
            {"compatibility", "bbn-cache-1"}, {"dependencies", json::array()}, {"generator", std::string(40, 'a')},
            {"sources", {{"fixture", "generated"}}}, {"attribution", "Generated"},
            {"coverage", {{"type", "MultiPolygon"},
                          {"coordinates", json::parse("[[[[0,0],[1,0],[1,1],[0,1],[0,0]]]]")}}},
            {"installed_size", installed}, {"file_count", files.size()}, {"compressed_size", frame.size()},
            {"content_sha256", sha256(stream)}, {"volumes", parts}};
    }
    Pack(std::string_view revision, const Files& files, std::size_t volumeSize = 700'001)
        : Pack(revision, files, records(files), compress(records(files)), volumeSize) {}

    fs::path save(const fs::path& directory) const {
        fs::remove_all(directory);
        fs::create_directories(directory);
        for (std::size_t i = 0; i < volumes.size(); ++i)
            writeFile(directory / manifest.at("volumes")[i].at("name").get<std::string>(), volumes[i]);
        const auto path = directory / (std::string(pack) + ".manifest.json");
        writeFile(path, manifest.dump());
        return path;
    }
};

// The simulated server.
const Pack* served{};
json others = json::array(); // Offered beside the served pack.
std::function<void(std::string& piece, std::size_t volume, std::uint64_t position)> disturb;
bool refuseRange{};
std::uint64_t transferred{};
int requests{}, resumes{};

std::string run(std::vector<std::string> args, bool success = true, const std::atomic_bool* cancel = nullptr) {
    std::ostringstream out;
    const int status = bbn::packs::run(args, out, cancel);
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
    expect(url == std::string(origin) + "catalog-v2/catalog.json", "Unexpected catalogue address");
    auto packs = others;
    packs.push_back(served->manifest);
    const auto text = json{{"version", chart::packVersion}, {"packs", packs}}.dump();
    expect(text.size() < limit, "Oversize catalogue");
    writeFile(path, text);
}
void fetchHttps(const std::string& url, const fs::path& path, std::uint64_t limit, std::stop_token stop,
                const HttpFetchOptions& options, HttpFetchResult& result) {
    ++requests;
    if (options.resumeFrom) ++resumes;
    if (options.resumeFrom && std::exchange(refuseRange, false)) {
        result.rangeRefused = true;
        throw RetryableDownloadError("Range refused");
    }
    expect(url.starts_with(std::string(origin) + std::string(pack) + "-v2-"), "Unexpected volume address");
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
    auto pattern = (fs::temp_directory_path() / "bbn-pack-install-XXXXXX").string();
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
            bbn::packs::configure(root, nullptr);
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

        expectTree(install(good, true).first, good, files);
        // A frame that ends exactly at a full decoded block.
        {
            Files exact{{"hydro/hydro.sqlite", tides}, {"z.bin", ""}};
            exact["z.bin"] = noise((4 << 20) - records(exact).size(), 3);
            expect(records(exact).size() == 4 << 20, "Fixture size");
            const Pack aligned("r1", exact);
            expectTree(install(aligned, true).first, aligned, exact);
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

        // A broken connection resumes without repeating or skipping bytes.
        root = fresh();
        disturb = [broken = false](std::string&, std::size_t volume, std::uint64_t at) mutable {
            if (volume == 1 && at > 300'000 && !std::exchange(broken, true))
                throw chart::RetryableDownloadError("Interrupted");
        };
        run(download);
        expect(resumes == 1 && transferred == total, "Interrupted volume was not resumed");
        expectTree(root, good, files);

        // Damaged bytes reach the extractor before the volume checksum.
        root = fresh();
        disturb = [damaged = false](std::string& piece, std::size_t volume, std::uint64_t at) mutable {
            if (volume == 1 && at > 300'000 && !std::exchange(damaged, true)) piece[0] ^= 1;
        };
        run(download);
        expect(!resumes && transferred == total + good.volumes[1].size(), "Damaged volume was not repeated once");
        expectTree(root, good, files);

        // A refused range discards bytes that the extractor has consumed.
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
            expect(bbn::packs::run(download, out, &log.cancel) != 0 && log.cancel, "Pause while saving was ignored");
            expect(run({"--list-installed-packs", "--json", "--offline"}).find("\"packs\":[]") != std::string::npos,
                   "Paused pack was activated");
        }
        run(download);
        expect(requests == static_cast<int>(good.volumes.size()) && transferred == total,
               "Pack paused while saving was downloaded again");
        expectTree(root, good, files);

        // Packs of version 1 cannot be installed. Those of an earlier release are
        // not drawn, but can be listed, updated and removed.
        {
            auto old = good;
            old.manifest["version"] = 1;
            rejected(old, "has version 1, but this release reads version 2");
            const Pack next("r2", files);
            const auto downgraded = [&] {
                served = &good;
                root = fresh();
                run(download);
                expect(chart::packRoots().size() == 1, "Installed pack is not in use");
                const auto name = (root / "registry.sqlite").u8string();
                const auto db = sqlite::open(reinterpret_cast<const char*>(name.c_str()), SQLITE_OPEN_READWRITE);
                sqlite::execute(db.get(), "UPDATE active SET manifest=json_set(manifest,'$.version',1)");
                bbn::packs::configure(root, nullptr);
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

        // Every way of naming the pack downloads it, and the result says so.
        for (const auto& command : {std::vector<std::string>{"--download-pack=" + std::string(pack)},
                                    std::vector<std::string>{"--with-tides-currents"}}) {
            served = &good;
            root = fresh();
            std::ostringstream out;
            expect(bbn::packs::run(command, out, nullptr, {.agree = {}, .viewer = "viewer-command"}) == 0,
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
            bbn::packs::configure(root, [](const std::string&, const fs::path&, std::ostream&, std::stop_token) {
                throw std::runtime_error("Provider unreachable");
            });
            refused({"--download-pack", "brazil-raster", "--with-tides-currents"},
                    "Not installed: brazil-raster (Provider unreachable)");
            expectTree(root, good, files);
            others = json::array();
        }

        // Nothing is transferred before the NOAA agreement is accepted.
        {
            auto noaa = good;
            noaa.manifest["sources"]["noaa"] = {{"terms_url", bbn::packs::noaaAgreementUrl},
                                                {"terms_sha256", bbn::packs::noaaAgreementSha256}};
            served = &noaa;
            root = fresh();
            int questions{};
            const auto answer = [&](std::vector<std::string> args, bool agree, int expected) {
                std::ostringstream out;
                const bbn::packs::Console console{.agree = [&] { ++questions; return agree; }, .viewer = {}};
                expect(bbn::packs::run(args, out, nullptr, console) == expected, "Unexpected answer: " + out.str());
                return out.str();
            };
            const auto declined = answer(download, false, bbn::packs::agreementRequired);
            expect(declined.find("NOAA charts: " + std::string(pack)) != std::string::npos &&
                   declined.ends_with("--accept-noaa-enc\n"), "Unclear refusal: " + declined);
            std::ostringstream unattended;
            expect(bbn::packs::run(download, unattended) == bbn::packs::agreementRequired, "Agreement was skipped");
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
    bbn::packs::configure({}, nullptr);
    fs::remove_all(work, ignored);
    return status;
}
