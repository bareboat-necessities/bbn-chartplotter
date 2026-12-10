/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/charts.hpp"
#include "charts/cache.hpp"
#include "charts/chart_plan.hpp"
#include "charts/inventory_store.hpp"
#include "downloader/downloads.hpp"
#include "downloader/enc_archive.hpp"
#include "enc/catalogue.hpp"
#include "enc/enc.hpp"
#include "enc/feature_model.hpp"
#include "noaa/noaa_cell.hpp"
#include "scheduler/job_window.hpp"
#include "scheduler/resource_manager.hpp"
#include "util/cache_file.hpp"

#ifdef BBN_HAS_FEATURE_DATABASE
#include "charts/feature_store.hpp"
#endif

#include <openssl/evp.h>
#include <cpl_vsi.h>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <utility>

namespace chart {
namespace {

namespace fs = std::filesystem;

void checkStop(const std::stop_token& stop) {
    if (stop.stop_requested()) {
        throw std::runtime_error("Chart preparation canceled");
    }
}

class TemporaryDirectory {
public:
    explicit TemporaryDirectory(const fs::path& parent) {
        auto pattern = (parent / ".staging-XXXXXX").string();
        if (::mkdtemp(pattern.data()) == nullptr) {
            throw std::system_error(errno, std::generic_category(), "Create staging directory");
        }
        path_ = std::move(pattern);
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    TemporaryDirectory(const TemporaryDirectory&) = delete;
    TemporaryDirectory& operator=(const TemporaryDirectory&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

// Retaken if pruning unlinked the lock file meanwhile.
class CacheLock {
public:
    explicit CacheLock(const fs::path& file, std::stop_token stop) {
        for (;;) {
            checkStop(stop);
            descriptor_ = ::open(file.c_str(), O_RDONLY | O_CREAT | O_CLOEXEC, 0600);
            if (descriptor_ < 0) {
                throw std::system_error(errno, std::generic_category(), "Open chart cache lock");
            }
            try {
                const int mode = stop.stop_possible() ? LOCK_EX | LOCK_NB : LOCK_EX;
                // Retry quickly at first: most holders finish a cache read within a few milliseconds.
                auto delay = std::chrono::microseconds(500);
                while (::flock(descriptor_, mode) != 0) {
                    const int error = errno;
                    checkStop(stop);
                    if (error == EWOULDBLOCK) {
                        std::this_thread::sleep_for(delay);
                        delay = std::min<std::chrono::microseconds>(delay * 2, std::chrono::milliseconds(20));
                    } else if (error != EINTR) {
                        throw std::system_error(error, std::generic_category(), "Lock chart cache");
                    }
                }
            } catch (...) {
                ::close(descriptor_);
                throw;
            }
            struct stat held {}, current {};
            if (::fstat(descriptor_, &held) == 0 && ::stat(file.c_str(), &current) == 0 &&
                held.st_dev == current.st_dev && held.st_ino == current.st_ino) {
                return;
            }
            ::close(descriptor_);
        }
    }
    ~CacheLock() { ::close(descriptor_); }
    CacheLock(const CacheLock&) = delete;
    CacheLock& operator=(const CacheLock&) = delete;

private:
    int descriptor_{-1};
};

class ChartMemoryLimit : public std::runtime_error {
public:
    explicit ChartMemoryLimit(const std::string& source)
        : std::runtime_error("Degraded chart coverage: managed CPU budget exceeded for " + source) {}
};

struct PreparationResult {
    std::optional<Chart> chart{};
    std::exception_ptr error{};
    bool warmed{};
    bool downloadFailed{};
    std::string refreshFailure{};
};

using PreparationBatch = JobWindow<PreparationResult>;

// A refresh downloads into <cell>.refresh beside the cached archive, under the
// cell's lock. An interrupted transfer leaves its partial file there for the
// next refresh to resume. An archive staged there is removed unless committed.
class RefreshStaging {
public:
    RefreshStaging(const fs::path& directory, const std::string& id)
        : path_(directory / (id + ".refresh")), archive_(path_ / (id + ".zip")) {
        fs::create_directories(path_);
    }
    ~RefreshStaging() {
        discardNoaaCell(archive_);
        // Succeeds only once no partial download remains.
        std::error_code ignored;
        fs::remove(path_, ignored);
    }
    RefreshStaging(const RefreshStaging&) = delete;
    RefreshStaging& operator=(const RefreshStaging&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
    fs::path archive_;
};

struct StagedNoaaCell {
    // A conditional refresh returns the cached archive if NOAA has not
    // changed it. Replacing a damaged archive downloads it whole.
    StagedNoaaCell(const fs::path& directory, const std::string& id, std::shared_ptr<CacheLock> held,
                   std::stop_token stop, bool conditional)
        : lock(std::move(held)), staging(directory, id),
          archive(downloadNoaaCell(id, staging.path(), true, stop,
                                   conditional ? directory / (id + ".zip") : fs::path{})) {}

    // Declared first, so the lock is released after the staging directory is cleaned.
    std::shared_ptr<CacheLock> lock;
    RefreshStaging staging;
    fs::path archive;
};

struct DownloadResult {
    std::shared_ptr<const StagedNoaaCell> staged;
    std::exception_ptr error;
    bool checked{};
    std::string refreshFailure;
};

// Network operations run separately from the shared CPU workers. Refreshes
// retain their cell lock and a private ZIP until preparation commits it.
class NoaaDownloads {
public:
    // Downloads run at most `ahead` cells beyond those delivered.
    NoaaDownloads(const ChartSources& sources, const std::vector<std::string>& cells, std::size_t ahead,
                  PreparationBatch& preparation, std::stop_token stop, const CellCancellation* skip = nullptr)
        : directory_(sources.cacheDirectory / "noaa"), cells_(cells), preparation_(preparation), skip_(skip),
          parentStop_(stop, [this] { cancellation_.request_stop(); }),
          policy_(sources.cellRefresh), refresh_(sources.refresh), offline_(sources.offline),
          resources_(sources.resources),
          ahead_(ahead), limit_(std::min(ahead_, cells.size())), results_(offline_ ? 0 : cells.size()) {
        fs::create_directories(directory_);
        if (offline_) return;
        const auto count = std::min<std::size_t>(std::max(1u, sources.downloadJobs), cells.size());
        workers_.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            workers_.emplace_back([this](std::stop_token stop) { download(stop); });
        }
    }
    ~NoaaDownloads() { cancellation_.request_stop(); }

    std::optional<DownloadResult> take(std::size_t index) {
        if (offline_) return DownloadResult{};
        const std::lock_guard lock(mutex_);
        return std::exchange(results_[index], std::nullopt);
    }

    void advance(std::size_t completed) {
        if (offline_) return;
        const std::lock_guard lock(mutex_);
        limit_ = std::min(ahead_ + completed, cells_.size());
        changed_.notify_all();
    }

    void replace(std::size_t index) {
        const std::lock_guard lock(mutex_);
        retries_.push_back(index);
        changed_.notify_one();
    }

private:
    void download(std::stop_token stop) {
        const std::stop_callback cancel(stop, [this] { cancellation_.request_stop(); });
        const auto token = cancellation_.get_token();
        for (;;) {
            std::size_t index;
            bool refresh = refresh_;
            bool replace = false;
            {
                std::unique_lock lock(mutex_);
                if (!changed_.wait(lock, token, [&] { return !retries_.empty() || next_ < limit_; })) return;
                if (token.stop_requested()) return;
                if (retries_.empty()) {
                    index = next_++;
                } else {
                    index = retries_.front();
                    retries_.pop_front();
                    refresh = true;
                    replace = true;
                }
            }
            DownloadResult result;
            if (skip_ && skip_->cancelled(cells_[index])) {
                // The view moved away before this download started.
                {
                    const std::lock_guard lock(mutex_);
                    results_[index] = std::move(result);
                }
                preparation_.wake();
                continue;
            }
            const auto& cell = cells_[index];
            const auto saved = directory_ / (cell + ".zip");
            try {
                // Leaving the view stops this cell's transfer as well as the
                // batch's. A stopped transfer resumes from its partial file.
                std::stop_source either;
                const std::stop_callback batchStop(token, [&either] { either.request_stop(); });
                std::optional<std::stop_callback<std::function<void()>>> cellStop;
                if (skip_) cellStop.emplace(skip_->token(cell), [&either] { either.request_stop(); });
                const auto cellToken = either.get_token();
                auto lock = std::make_shared<CacheLock>(saved.string() + ".lock", cellToken);
                ResourceReservation transfer;
                if (resources_) {
                    auto charge = resources_->reserve(ResourceKind::download, 256 * 1024, cellToken);
                    checkStop(cellToken);
                    if (!charge) throw ChartMemoryLimit(cell);
                    transfer = std::move(*charge);
                }
                const bool existed = fs::is_regular_file(saved);
                if (existed && (replace || (refresh && policy_.manualSince == RefreshTime{}) ||
                                readRefreshStatus(saved).due(policy_, refreshNow()))) {
                    result.checked = true;
                    result.staged = std::make_shared<StagedNoaaCell>(directory_, cell, std::move(lock), cellToken,
                                                                     !replace);
                } else {
                    // Keep the first validated download if movement cancels preparation.
                    result.checked = !existed;
                    downloadNoaaCell(cell, directory_, false, cellToken);
                }
            } catch (const std::exception& failure) {
                std::error_code ignored;
                if (result.checked && !token.stop_requested() && (!skip_ || !skip_->cancelled(cell))) {
                    noteRefresh(saved, failure.what());
                }
                if (result.checked && !replace && fs::is_regular_file(saved, ignored)) {
                    result.refreshFailure = failure.what();
                } else {
                    result.error = std::current_exception();
                }
            }
            {
                const std::lock_guard lock(mutex_);
                results_[index] = std::move(result);
            }
            preparation_.wake();
        }
    }

    const fs::path directory_;
    const std::vector<std::string>& cells_;
    PreparationBatch& preparation_;
    const CellCancellation* skip_;
    std::stop_source cancellation_;
    std::stop_callback<std::function<void()>> parentStop_;
    RefreshPolicy policy_;
    const bool refresh_;
    const bool offline_;
    std::shared_ptr<ResourceManager> resources_;
    const std::size_t ahead_;
    std::size_t limit_;
    std::size_t next_{};
    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::deque<std::size_t> retries_;
    std::vector<std::optional<DownloadResult>> results_;
    std::vector<std::jthread> workers_;
};

std::optional<Chart> cachedChart(const fs::path& file) {
    if (!fs::exists(file)) {
        return std::nullopt;
    }
    try {
        auto chart = readCache(file);
        markCacheEntryUsed(file);
        return chart;
    } catch (const std::exception& error) {
        std::osyncstream(std::cerr) << file << ": " << error.what() << "\nRebuilding chart cache\n";
        return std::nullopt;
    }
}

std::vector<fs::path> localCellUpdates(const fs::path& base) {
    std::vector<fs::path> inputs;
    const auto parent = base.has_parent_path() ? base.parent_path() : fs::path{"."};
    for (const auto& item : fs::directory_iterator(parent)) {
        const auto extension = item.path().extension().string();
        if (item.path().stem() == base.stem() && extension.size() == 4 &&
            extension.find_first_not_of("0123456789", 1) == std::string::npos &&
            item.is_regular_file()) {
            inputs.push_back(item.path());
        }
    }
    std::ranges::sort(inputs);
    return inputs;
}

std::string hashSources(const std::vector<fs::path>& paths, std::stop_token stop, std::string_view context) {
    using Digest = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;
    Digest digest(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    if (!digest || EVP_DigestInit_ex(digest.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("Could not initialize the chart source hash");
    }
    auto update = [&](const void* data, std::size_t size) {
        if (EVP_DigestUpdate(digest.get(), data, size) != 1) {
            throw std::runtime_error("Could not hash chart source");
        }
    };
    if (!context.empty()) {
        update(context.data(), context.size());
    }
    std::array<char, 64 * 1024> buffer{};
    for (const auto& path : paths) {
        checkStop(stop);
        const std::string name = path.filename().string();
        const std::string length = std::to_string(fs::file_size(path));
        update(name.c_str(), name.size() + 1);
        update(length.c_str(), length.size() + 1);

        std::ifstream input(path, std::ios::binary);
        if (!input) {
            throw std::runtime_error("Cannot read chart source " + path.string());
        }
        while (input.read(buffer.data(), buffer.size()) || input.gcount() != 0) {
            checkStop(stop);
            update(buffer.data(), static_cast<std::size_t>(input.gcount()));
        }
        if (!input.eof() || input.bad()) {
            throw std::runtime_error("Cannot hash chart source " + path.string());
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned length{};
    if (EVP_DigestFinal_ex(digest.get(), bytes.data(), &length) != 1) {
        throw std::runtime_error("Could not finish the chart source hash");
    }
    constexpr char hex[] = "0123456789abcdef";
    std::string key;
    key.reserve(static_cast<std::size_t>(length) * 2);
    for (unsigned i = 0; i < length; ++i) {
        key += hex[bytes[i] >> 4U];
        key += hex[bytes[i] & 15U];
    }
    return key;
}

// Identity of the inputs as the file system reports it. Equal identities mean
// the files were not rewritten, so their stored digest still applies. The
// change time catches rewrites that restore the modification time; a rename
// also updates it, which costs one extra hash after a download is committed.
std::optional<std::string> sourceIdentity(const std::vector<fs::path>& paths, std::string_view context) {
    std::string identity = "sources-v2\n";
    identity += context;
    const auto nanoseconds = [](const timespec& time) {
        return static_cast<unsigned long long>(static_cast<long long>(time.tv_sec) * 1'000'000'000LL + time.tv_nsec);
    };
    for (const auto& path : paths) {
        struct stat info {};
        if (::stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return std::nullopt;
        identity += '\n';
        identity += path.filename().string();
        identity += '\0';
        for (const auto value : {static_cast<unsigned long long>(info.st_dev),
                                 static_cast<unsigned long long>(info.st_ino),
                                 static_cast<unsigned long long>(info.st_size),
                                 nanoseconds(info.st_mtim), nanoseconds(info.st_ctim)}) {
            identity += ' ';
            identity += std::to_string(value);
        }
    }
    return identity;
}

bool hexDigest(std::string_view text) {
    return text.size() == 64 && text.find_first_not_of("0123456789abcdef") == std::string_view::npos;
}

struct RememberedDigests {
    std::mutex mutex;
    std::unordered_map<std::string, std::string> digests;
};

RememberedDigests& rememberedDigests() {
    static RememberedDigests remembered;
    return remembered;
}

fs::path storedDigest(const fs::path& cacheDirectory, const std::string& identity) {
    return cacheDirectory / "fingerprints" / hashSources({}, {}, identity);
}

void rememberDigest(const std::string& identity, const std::string& digest, const fs::path& cacheDirectory) {
    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        remembered.digests.insert_or_assign(identity, digest);
    }
    if (cacheDirectory.empty()) return;
    const auto line = digest + '\n';
    try {
        publishFile(storedDigest(cacheDirectory, identity),
                    {std::span(reinterpret_cast<const std::uint8_t*>(line.data()), line.size())});
    } catch (const std::exception&) {
    }
}

// Digests are kept in memory and in the cache, keyed by the files' identity,
// so unchanged sources are hashed once.
std::string fingerprint(const std::vector<fs::path>& paths, std::stop_token stop, std::string_view context = {},
                        const fs::path& cacheDirectory = {}) {
    if (paths.empty()) return hashSources(paths, stop, context);
    const auto identity = sourceIdentity(paths, context);
    if (!identity) return hashSources(paths, stop, context);

    {
        auto& remembered = rememberedDigests();
        const std::scoped_lock lock(remembered.mutex);
        if (const auto found = remembered.digests.find(*identity); found != remembered.digests.end()) {
            return found->second;
        }
    }
    if (!cacheDirectory.empty()) {
        const auto stored = storedDigest(cacheDirectory, *identity);
        std::ifstream input(stored);
        std::string digest;
        if (input >> digest && hexDigest(digest)) {
            markCacheEntryUsed(stored);
            auto& remembered = rememberedDigests();
            const std::scoped_lock lock(remembered.mutex);
            remembered.digests.insert_or_assign(*identity, digest);
            return digest;
        }
    }
    auto digest = hashSources(paths, stop, context);
    // Remember the digest only if the files did not change while being read.
    if (sourceIdentity(paths, context) == identity) rememberDigest(*identity, digest, cacheDirectory);
    return digest;
}

void renamedSource(const fs::path& from, const fs::path& to, const std::string& digest,
                   const fs::path& cacheDirectory) {
    if (from.filename() != to.filename()) return;
    if (const auto identity = sourceIdentity({to}, {})) rememberDigest(*identity, digest, cacheDirectory);
}

bool simplifiedSymbols(const NativePortrayalOptions& portrayal) {
    return portrayal.simplified_symbols.value_or(false);
}

std::string portrayalKey(const NativePortrayalOptions& portrayal, std::string_view layoutDigest,
                         std::stop_token stop) {
    std::ostringstream key;
    key.imbue(std::locale::classic());
    key.precision(std::numeric_limits<double>::max_digits10);
    key << layoutDigest;
    const auto append = [&](const auto& value) {
        key << ':';
        if (value) {
            key << *value;
        }
    };
    append(portrayal.safety_depth);
    append(portrayal.safety_contour);
    append(portrayal.shallow_contour);
    append(portrayal.deep_contour);
    append(portrayal.two_shades);
    append(portrayal.shallow_pattern);
    append(portrayal.show_contour_labels);
    // Key the effective style so default renders share explicit traditional meshes.
    key << ':' << simplifiedSymbols(portrayal);
    append(portrayal.plain_boundaries);
    append(portrayal.data_quality);
    append(portrayal.shallow_water_dangers);
    if (portrayal.date_range) {
        key << ':' << portrayal.date_range->first.time_since_epoch().count()
            << ',' << portrayal.date_range->last.time_since_epoch().count();
    }
    if (portrayal.labelScale != 100) key << ":labels=" << portrayal.labelScale;
    return hashSources({}, stop, key.str());
}

bool chartOneCell(const fs::path& path) {
    auto stem = path.stem().string();
    for (auto& character : stem) {
        if (character >= 'a' && character <= 'z') {
            character = static_cast<char>(character - 'a' + 'A');
        }
    }
    return stem == "AA4C1XMS" || (stem.size() == 8 && stem.starts_with("AA5C1"));
}

PortrayalSettings settingsFor(const NativePortrayalOptions& options, const fs::path& path) {
    PortrayalSettings settings;
    settings.chart_one = chartOneCell(path);
    settings.safety_depth = options.safety_depth.value_or(settings.chart_one ? 8.0 : settings.safety_depth);
    settings.safety_contour = options.safety_contour.value_or(settings.chart_one ? 10.0 : settings.safety_contour);
    settings.shallow_contour = options.shallow_contour.value_or(
        std::min(settings.shallow_contour, settings.safety_contour));
    settings.deep_contour = options.deep_contour.value_or(
        std::max(settings.deep_contour, settings.safety_contour));
    settings.two_shades = options.two_shades.value_or(!settings.chart_one);
    settings.shallow_pattern = options.shallow_pattern.value_or(false);
    settings.show_contour_labels = options.show_contour_labels.value_or(settings.chart_one);
    settings.simplified_symbols = simplifiedSymbols(options);
    settings.plain_boundaries = options.plain_boundaries.value_or(!settings.chart_one);
    settings.data_quality = options.data_quality;
    settings.shallow_water_dangers = options.shallow_water_dangers.value_or(false);
    settings.date_range = options.date_range;
    if (!settings.two_shades &&
        (settings.shallow_contour > settings.safety_contour || settings.safety_contour > settings.deep_contour)) {
        throw std::invalid_argument("Four depth shades require shallow contour <= safety contour <= deep contour");
    }
    return settings;
}

class ChartCompiler {
public:
    ChartCompiler(const ChartSources& sources, std::stop_token stop)
        : portrayal_(sources.portrayal), cacheDirectory_(sources.cacheDirectory), resources_(sources.resources),
          inventory_(sources.cacheDirectory / "chart-inventory.sqlite") {
        checkStop(stop);
        if (!sources.featureDatabase.empty()) {
#ifdef BBN_HAS_FEATURE_DATABASE
            if (resources_) {
                auto charge = resources_->tryReserve(ResourceKind::featureIndex, 2 * 1024 * 1024);
                if (!charge) throw ChartMemoryLimit("SQLite page cache");
                pageCache_ = std::move(*charge);
            }
            featureStore_.emplace(sources.featureDatabase);
#else
            throw std::runtime_error("This build has no SQLite chart feature database support");
#endif
        }
        const auto cache = sources.cacheDirectory / "meshes" / CHART_CACHE_VERSION;
        try {
            catalogue_.emplace(sources.cacheDirectory, sources.catalogue, sources.offline, sources.portrayal.palette,
                               stop);
        } catch (const std::exception& error) {
            if (stop.stop_requested() || !sources.allowBasicPortrayal || !sources.catalogue.empty()) {
                throw;
            }
            std::cerr << "IHO portrayal unavailable: " << error.what()
                      << "\nUsing basic native portrayal\n";
        }
        if (catalogue_ && resources_) {
            const auto atlas = catalogue_->atlas();
            auto charge = resources_->tryReserve(ResourceKind::atlas,
                atlas->rgba.capacity() + atlas->palette.capacity() * sizeof(std::uint32_t));
            if (!charge) throw ChartMemoryLimit("symbol atlas");
            atlasMemory_ = std::move(*charge);
        }
        meshes_ = cache / (catalogue_ ? portrayalKey(sources.portrayal, catalogue_->layoutDigest(), stop)
                                      : "basic");
        fs::create_directories(meshes_);
    }

    const fs::path& meshes() const { return meshes_; }
    const fs::path& cacheDirectory() const { return cacheDirectory_; }
    InventoryStore& inventory() const { return inventory_; }

    ResourceReservation reservePreparation(const fs::path& source, const fs::path& mesh, std::stop_token stop) const {
        if (!resources_) return {};
        constexpr std::size_t base = 4 * 1024 * 1024;
        VSIStatBufL info{};
        const auto sourceBytes = VSIStatL(source.c_str(), &info) == 0 && info.st_size > 0
            ? static_cast<std::uint64_t>(info.st_size) : 0;
        const auto chartBytes = mesh.empty() ? 0 : chartCacheReadBytes(mesh);
        const std::size_t estimate = std::max<std::uint64_t>(chartBytes,
            base + std::min<std::uint64_t>(sourceBytes, 512ULL << 20) * 6);
        auto work = resources_->reserve(ResourceKind::preparation, estimate, stop);
        checkStop(stop);
        if (!work) throw ChartMemoryLimit(source.filename().string());
        return std::move(*work);
    }

    void retain(Chart& chart) const {
        if (!resources_) return;
        auto charge = resources_->tryReserve(ResourceKind::decodedChart, residentBytes(chart));
        if (!charge) throw ChartMemoryLimit(chart.id());
        chart.managedMemory = std::make_shared<ResourceReservation>(std::move(*charge));
    }

    std::optional<Chart> read(const fs::path& mesh) const {
        auto result = cachedChart(mesh);
        if (result) display(*result);
        return result;
    }

    // Attaches the symbol atlas to a compiled or cached chart. Its vertex colors
    // stay palette tokens, so the chart suits every palette.
    void display(Chart& chart) const {
        if (catalogue_) chart.atlas = catalogue_->atlas();
    }

    Chart compile(const fs::path& path, std::stop_token stop, const ChartDataset* dataset = nullptr) const {
        checkStop(stop);
        std::osyncstream(std::cerr) << "Preprocessing " << path.filename().string() << '\n';
        if (catalogue_) {
            auto result = catalogue_->compile(path, settingsFor(portrayal_, path), stop, portrayal_, dataset);
            result.atlas = catalogue_->atlas();
            return result;
        }
        if ((dataset && dataset->metadata.standard == EncStandard::s101) || (!dataset && isS101Cell(path))) {
            throw std::runtime_error("S-101 charts require the IHO portrayal catalogue");
        }
        return compileEnc(path, stop);
    }

#ifdef BBN_HAS_FEATURE_DATABASE
    FeatureStore* featureStore() const { return featureStore_ ? &*featureStore_ : nullptr; }
#endif

private:
    NativePortrayalOptions portrayal_;
    fs::path cacheDirectory_;
    std::shared_ptr<ResourceManager> resources_;
    ResourceReservation atlasMemory_;
    ResourceReservation pageCache_;
    mutable InventoryStore inventory_;
    std::optional<CatalogueCompiler> catalogue_;
#ifdef BBN_HAS_FEATURE_DATABASE
    mutable std::optional<FeatureStore> featureStore_;
#endif
    fs::path meshes_;
};

struct ChartIndex {
    const ChartCompiler& compiler;
    std::string source;
    std::string member;
    const std::string& fingerprint;

    [[nodiscard]] bool needed() const {
#ifdef BBN_HAS_FEATURE_DATABASE
        auto* store = compiler.featureStore();
        return store && !store->contains(source, member, fingerprint);
#else
        return false;
#endif
    }

    void write(const ChartDataset& dataset, std::stop_token stop) const {
#ifdef BBN_HAS_FEATURE_DATABASE
        compiler.featureStore()->replace(source, member, fingerprint, dataset, stop);
#else
        static_cast<void>(dataset);
        static_cast<void>(stop);
#endif
    }
};

std::string inventoryKey(const fs::path& path, const std::string& member) {
    const auto source = path.generic_string();
    return std::to_string(source.size()) + ':' + source + member;
}

InventoryRevision preparedRevision(ChartProvider provider, std::string identity, const fs::path& source,
                                   const std::string& member, const std::string& key,
                                   const ChartDataset& dataset, const Chart& chart,
                                   std::optional<std::size_t> archiveIndex = {}) {
    InventoryRevision revision;
    auto& cell = revision.cell;
    const auto& metadata = dataset.metadata;
    revision.identity = std::move(identity);
    revision.status = InventoryStatus::prepared;
    revision.producer = metadata.producer;
    revision.standard = metadata.standard == EncStandard::s57 ? "S-57" : "S-101";
    revision.horizontalCrs = metadata.horizontalCrs;
    revision.soundingDatum = metadata.depthDatum;
    revision.elevationDatum = metadata.elevationDatum;
    revision.soundingUnits = metadata.depthUnits;
    revision.elevationUnits = metadata.elevationUnits;
    const auto* issue = featureAttribute(metadata.sourceAttributes, "DSID_ISDT");
    if (issue) revision.issueDate = attributeText(*issue);
    std::error_code error;
    const auto bytes = fs::file_size(source, error);
    if (!error) revision.sourceBytes = bytes;
    cell.provider = provider;
    cell.source = source;
    cell.member = member;
    cell.cell = metadata.cell.empty() ? chart.name : metadata.cell;
    cell.edition = metadata.edition;
    cell.update = metadata.update;
    cell.fingerprint = key;
    cell.compilationScale = metadata.compilationScale ? metadata.compilationScale : chart.compilationScale;
    cell.usageBand = metadata.usageBand ? metadata.usageBand : chart.usageBand;
    cell.archiveIndex = archiveIndex;
    revision.polygons = datasetCoverage(dataset);
    for (const auto& polygon : revision.polygons) {
        if (!polygon.exclusion) cell.coverage.push_back(polygon.envelope);
    }
    if (!cell.coverage.empty()) revision.quality = CoverageQuality::cellPolygon;
    return revision;
}

std::optional<Chart> loadNoaa(const ChartSources& sources, const ChartCompiler& compiler, const std::string& cell,
                              std::stop_token stop, const StagedNoaaCell* staged = nullptr, bool warmOnly = false) {
    const auto& meshes = compiler.meshes();
    const auto downloads = sources.cacheDirectory / "noaa";
    const auto saved = downloads / (cell + ".zip");
    std::optional<CacheLock> lock;
    if (!staged) lock.emplace(saved.string() + ".lock", stop);
    if (warmOnly && !fs::is_regular_file(saved)) {
        throw std::runtime_error("No cached NOAA cell to prepare for " + cell);
    }
    if (sources.offline && !fs::is_regular_file(saved)) {
        throw std::runtime_error("No downloaded NOAA cell available offline for " + cell);
    }

    const auto& zip = staged ? staged->archive : saved;
    const auto key = fingerprint({zip}, stop, {}, sources.cacheDirectory);
    const ChartIndex index{compiler, saved.string(), {}, key};
    const bool needsIndex = index.needed();
    auto& inventory = compiler.inventory();
    const auto installed = inventory.active("installed", cell);
    const bool needsInventory = !installed || installed->cell.fingerprint != key;
    std::optional<ChartDataset> dataset;
    // A refresh that NOAA answered as unchanged keeps the cached archive, so its mesh still applies.
    const bool unchanged = staged && staged->archive == saved;
    const auto mesh = meshes / ("noaa-" + cell + '-' + key + ".mesh");
    auto work = compiler.reservePreparation(zip, mesh, stop);
    auto prepare = [&]() -> std::optional<Chart> {
        std::optional<Chart> cached;
        if (!sources.refresh || unchanged) {
            if (warmOnly && !needsIndex && !needsInventory && fs::is_regular_file(mesh)) return std::nullopt;
            cached = compiler.read(mesh);
            if (cached && !needsIndex && !needsInventory) return cached;
        }
        const auto paths = listEncArchiveCells(zip, stop);
        const auto base = std::ranges::find_if(paths, [&](const fs::path& path) {
            return path.stem() == cell;
        });
        if (base == paths.end()) {
            throw std::runtime_error("NOAA archive did not contain " + cell + ".000");
        }
        if (needsIndex || needsInventory) dataset.emplace(readChartDataset(*base, stop));
        if (cached) return cached;
        auto result = compiler.compile(*base, stop, dataset ? &*dataset : nullptr);
        writeCache(mesh, result);
        compiler.display(result);
        return result;
    };
    auto result = prepare();
    checkStop(stop);
    std::optional<InventoryRevision> revision;
    if (needsInventory && result && dataset) {
        revision = preparedRevision(ChartProvider::noaa, cell, zip, {}, key, *dataset, *result);
        revision->cell.source = saved;
    }
    // Validate and write the feature database before replacing the archive.
    if (needsIndex && dataset) index.write(*dataset, stop);
    // An unchanged refresh returns the cached archive itself.
    if (staged && staged->archive != saved) {
        commitNoaaCell(staged->archive, saved);
        renamedSource(staged->archive, saved, key, sources.cacheDirectory);
    }
    if (revision && !inventory.activate("installed", *revision,
                                        installed ? installed->cell.fingerprint : std::string{}, stop)) {
        throw std::runtime_error("A newer chart generation superseded " + cell);
    }
    if (result) {
        result->encSource = {saved, std::nullopt, key};
        work.reset();
        compiler.retain(*result);
    }
    return result;
}

Chart loadLocalCell(const fs::path& source, const ChartCompiler& compiler, std::stop_token stop) {
    const std::string key = fingerprint(localCellUpdates(source), stop, {}, compiler.cacheDirectory());
    const auto mesh = compiler.meshes() / ("cell-" + key + ".mesh");
    const CacheLock lock(mesh.string() + ".lock", stop);
    auto work = compiler.reservePreparation(source, mesh, stop);
    auto cached = compiler.read(mesh);
    const ChartIndex index{compiler, source.string(), {}, key};
    const auto needsIndex = index.needed();
    const auto identity = inventoryKey(source, {});
    auto& inventory = compiler.inventory();
    const auto installed = inventory.active("installed", identity);
    const bool needsInventory = !installed || installed->cell.fingerprint != key;
    if (cached && !needsIndex && !needsInventory) {
        cached->encSource = {source, std::nullopt, key};
        work.reset();
        compiler.retain(*cached);
        return std::move(*cached);
    }
    std::optional<ChartDataset> dataset;
    if (needsIndex || needsInventory) dataset.emplace(readChartDataset(source, stop));
    auto result = cached ? std::move(*cached) : compiler.compile(source, stop, dataset ? &*dataset : nullptr);
    if (fingerprint(localCellUpdates(source), stop, {}, compiler.cacheDirectory()) != key) {
        throw std::runtime_error("ENC cell changed during preprocessing: " + source.string());
    }
    if (!cached) writeCache(mesh, result);
    if (needsIndex && dataset) index.write(*dataset, stop);
    if (needsInventory && !inventory.activate("installed",
            preparedRevision(ChartProvider::local, identity, source, {}, key, *dataset, result),
            installed ? installed->cell.fingerprint : std::string{}, stop)) {
        throw std::runtime_error("A newer chart generation superseded " + source.string());
    }
    result.encSource = {source, std::nullopt, key};
    work.reset();
    compiler.retain(result);
    return result;
}

Chart loadInventoryCell(const ChartInventoryCell& cell, const ChartCompiler& compiler, std::stop_token stop) {
    if (!cell.archiveIndex) {
        auto result = loadLocalCell(cell.source, compiler, stop);
        if (result.encSource.fingerprint != cell.fingerprint) {
            throw std::runtime_error("ENC cell changed after inventory discovery: " + cell.source.string());
        }
        result.inventoryId = cell.id();
        return result;
    }

    const auto group = compiler.meshes() / ("archive-" + cell.fingerprint);
    const CacheLock lock(group.string() + ".lock", stop);
    const auto mesh = group / (std::to_string(*cell.archiveIndex + 1) + ".mesh");
    const auto path = fs::path("/vsizip/{" + cell.source.string() + '}') / cell.member;
    const ChartIndex index{compiler, cell.source.string(), cell.member, cell.fingerprint};
    const auto verify = [&] {
        if (fingerprint({cell.source}, stop, {}, compiler.cacheDirectory()) != cell.fingerprint) {
            throw std::runtime_error("ENC archive changed after inventory discovery: " + cell.source.string());
        }
    };
    verify();
    auto work = compiler.reservePreparation(path, mesh, stop);
    auto cached = compiler.read(mesh);
    const auto needsIndex = index.needed();
    const auto identity = inventoryKey(cell.source, cell.member);
    auto& inventory = compiler.inventory();
    const auto installed = inventory.active("installed", identity);
    const bool needsInventory = !installed || installed->cell.fingerprint != cell.fingerprint;
    std::optional<ChartDataset> dataset;
    if (needsIndex || needsInventory) dataset.emplace(readChartDataset(path, stop));
    auto result = cached ? std::move(*cached) : compiler.compile(path, stop, dataset ? &*dataset : nullptr);
    verify();
    if (!cached) {
        fs::create_directories(group);
        writeCache(mesh, result);
    }
    if (needsIndex && dataset) index.write(*dataset, stop);
    if (needsInventory && !inventory.activate("installed",
            preparedRevision(ChartProvider::local, identity, cell.source, cell.member, cell.fingerprint,
                             *dataset, result, cell.archiveIndex),
            installed ? installed->cell.fingerprint : std::string{}, stop)) {
        throw std::runtime_error("A newer chart generation superseded " + cell.member);
    }
    markCacheEntryUsed(group);
    result.encSource = {cell.source, cell.archiveIndex, cell.fingerprint};
    result.inventoryId = cell.id();
    work.reset();
    compiler.retain(result);
    return result;
}

void streamLocalArchive(const fs::path& source, const ChartCompiler& compiler, WorkerPool& pool,
                        const std::function<void(Chart)>& onChart, std::stop_token stop) {
    const auto& meshes = compiler.meshes();
    const std::string key = fingerprint({source}, stop, {}, compiler.cacheDirectory());
    const auto group = meshes / ("archive-" + key);
    const CacheLock lock(group.string() + ".lock", stop);
    const auto archiveRoot = fs::path("/vsizip/{" + source.string() + '}');
    const auto indexFor = [&](const fs::path& base) {
        return ChartIndex{compiler, source.string(), base.lexically_relative(archiveRoot).generic_string(), key};
    };
    const auto verifySource = [&] {
        if (fingerprint({source}, stop, {}, compiler.cacheDirectory()) != key) {
            throw std::runtime_error("ENC archive changed during preprocessing: " + source.string());
        }
    };
    const auto paths = listEncArchiveCells(source, stop);
    if (paths.empty()) throw std::runtime_error("ENC archive contains no base cells: " + source.string());
    std::size_t delivered = 0;
    const auto streamMeshes = [&] {
        // An archive can contain thousands of cells. Only decode one cached
        // member at a time, and resume at the same index after repairing it.
        for (; delivered < paths.size(); ++delivered) {
            checkStop(stop);
            const auto mesh = group / (std::to_string(delivered + 1) + ".mesh");
            auto work = compiler.reservePreparation(paths[delivered], mesh, stop);
            auto cached = compiler.read(mesh);
            if (!cached) return false;
            const auto member = paths[delivered].lexically_relative(archiveRoot).generic_string();
            const auto identity = inventoryKey(source, member);
            auto& inventory = compiler.inventory();
            const auto installed = inventory.active("installed", identity);
            if (!installed || installed->cell.fingerprint != key) {
                const auto dataset = readChartDataset(paths[delivered], stop);
                verifySource();
                const auto revision = preparedRevision(ChartProvider::local, identity, source, member, key,
                                                        dataset, *cached, delivered);
                if (!inventory.activate("installed", revision,
                                        installed ? installed->cell.fingerprint : std::string{}, stop)) {
                    throw std::runtime_error("A newer chart generation superseded " + member);
                }
            }
            cached->encSource = {source, delivered, key};
            work.reset();
            compiler.retain(*cached);
            onChart(std::move(*cached));
        }
        // Pruning ages an exchange set by its directory.
        markCacheEntryUsed(group);
        return true;
    };
    std::ifstream manifest(group / "count");
    std::size_t count{};
    if (manifest >> count && count == paths.size()) {
#ifdef BBN_HAS_FEATURE_DATABASE
        if (auto* store = compiler.featureStore()) {
            for (const auto& base : paths) {
                checkStop(stop);
                const auto index = indexFor(base);
                if (!index.needed()) continue;
                const auto work = compiler.reservePreparation(base, {}, stop);
                const auto dataset = readChartDataset(base, stop);
                verifySource();
                index.write(dataset, stop);
            }
            store->removeOlderMembers(source.string(), key);
        }
#endif
        if (streamMeshes()) return;
    }

    const TemporaryDirectory temporary(meshes);
    const auto assembled = temporary.path() / "ready";
    fs::create_directory(assembled);
    // Cells finish in any order. Stage them on disk and publish in archive
    // order after the source identity and complete group are validated.
    PreparationBatch batch(pool);
    batch.run(paths.size(), stop, [&](std::size_t index) {
        batch.post(index, Priority::visibleChart, [&, index] {
            const auto work = compiler.reservePreparation(paths[index], {}, stop);
            const auto cellIndex = indexFor(paths[index]);
            std::optional<ChartDataset> dataset;
            if (cellIndex.needed()) dataset.emplace(readChartDataset(paths[index], stop));
            auto entry = compiler.compile(paths[index], stop, dataset ? &*dataset : nullptr);
            writeCache(assembled / (std::to_string(index + 1) + ".mesh"), entry);
            if (dataset) {
                verifySource();
                cellIndex.write(*dataset, stop);
            }
            return PreparationResult{};
        });
        return true;
    }, [&](std::size_t, PreparationResult entry) {
        if (entry.error) std::rethrow_exception(entry.error);
        return true;
    });
    checkStop(stop);
    verifySource();
    std::ofstream newManifest(assembled / "count");
    newManifest << paths.size() << '\n';
    newManifest.close();
    if (!newManifest) {
        throw std::runtime_error("Cannot write ENC archive cache manifest");
    }
    if (fs::exists(group)) {
        fs::rename(group, temporary.path() / "retired");
    }
    fs::rename(assembled, group);
#ifdef BBN_HAS_FEATURE_DATABASE
    if (auto* store = compiler.featureStore()) store->removeOlderMembers(source.string(), key);
#endif
    if (!streamMeshes()) throw std::runtime_error("Could not read the prepared ENC archive: " + source.string());
}

} // namespace

std::vector<fs::path> encSourceFiles(const EncSource& source) {
    if (source.path.empty()) return {};
    if (source.path.extension() == ".000") return localCellUpdates(source.path);
    return {source.path};
}

std::string encSourcesFingerprint(const std::vector<fs::path>& paths, std::stop_token stop,
                                  std::string_view context, const fs::path& cacheDirectory) {
    return fingerprint(paths, stop, context, cacheDirectory);
}

fs::path defaultCacheDirectory() {
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && fs::path(xdg).is_absolute()) {
        return fs::path(xdg) / "chartplotter";
    }
    const char* home = std::getenv("HOME");
    if (home && *home) {
        return fs::path(home) / ".cache" / "chartplotter";
    }
    throw std::runtime_error("Set HOME or provide --cache-dir");
}

CellCancellation::CellCancellation(const std::vector<std::string>& cells) {
    for (const auto& cell : cells) cells_.try_emplace(cell);
}

void CellCancellation::keepOnly(const std::vector<std::string>& keep) {
    const std::unordered_set<std::string_view> wanted(keep.begin(), keep.end());
    const std::lock_guard lock(mutex_);
    for (auto& [cell, source] : cells_) {
        if (!wanted.contains(cell) && cancelled_.insert(cell).second) source.request_stop();
    }
}

bool CellCancellation::cancelled(const std::string& cell) const {
    const std::lock_guard lock(mutex_);
    return cancelled_.contains(cell);
}

std::stop_token CellCancellation::token(const std::string& cell) const {
    const std::lock_guard lock(mutex_);
    const auto found = cells_.find(cell);
    return found == cells_.end() ? std::stop_token{} : found->second.get_token();
}

void streamCharts(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                  const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                  WorkerPool* pool) {
    std::optional<WorkerPool> owned;
    if (!pool) pool = &owned.emplace();
    ChartLoader loader(*pool);
    loader.stream(sources, onChart, onProgress, stop);
}

struct ChartLoader::Impl {
    explicit Impl(WorkerPool& workers) : pool(workers) {}

    WorkerPool& pool;
    std::optional<ChartCompiler> compiler;

    const ChartCompiler& prepareCompiler(const ChartSources& sources, std::stop_token stop,
                                         Priority priority) {
        if (!compiler) pool.submit(priority, [&] { compiler.emplace(sources, stop); }).get();
        return *compiler;
    }
};

ChartLoader::ChartLoader(WorkerPool& pool) : impl_(std::make_unique<Impl>(pool)) {}
ChartLoader::~ChartLoader() = default;

namespace {

template <class Deliver>
void prepareLocalCells(WorkerPool& pool, const ChartCompiler& compiler,
                       const std::vector<const ChartInventoryCell*>& cells, Priority priority,
                       std::stop_token stop, CellCancellation* cancellation, Deliver deliver) {
    PreparationBatch batch(pool);
    batch.run(cells.size(), stop, [&](std::size_t index) {
        batch.post(index, priority, [&, index] {
            const auto& cell = *cells[index];
            std::stop_source either;
            const std::stop_callback batchStop(stop, [&] { either.request_stop(); });
            const std::stop_callback cellStop(cancellation ? cancellation->token(cell.id()) : std::stop_token{},
                                              [&] { either.request_stop(); });
            return PreparationResult{.chart = loadInventoryCell(cell, compiler, either.get_token())};
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        if (cancellation && cancellation->cancelled(cells[index]->id())) result = {};
        deliver(index, std::move(result));
        return true;
    });
}

template <class EnsureCompiler, class Deliver>
void prepareNoaa(WorkerPool& pool, const ChartSources& sources, const std::vector<std::string>& cells,
                 std::stop_token stop, bool warmOnly, Priority priority, EnsureCompiler ensureCompiler, Deliver deliver,
                 CellCancellation* cancellation = nullptr) {
    if (cells.empty() || stop.stop_requested()) return;
    std::vector<bool> retried(cells.size());
    // Refreshes hold a cell lock and a staged archive until preparation commits them.
    const std::size_t ahead = pool.size() + (sources.refresh ? 0 : sources.downloadJobs);
    PreparationBatch batch(pool, ahead);
    NoaaDownloads downloads(sources, cells, ahead, batch, stop, cancellation);
    const auto& compiler = ensureCompiler(priority);
    std::size_t delivered = 0;
    batch.run(cells.size(), stop, [&](std::size_t index) {
        auto source = downloads.take(index);
        if (!source) return false;
        if (source->error) {
            batch.complete(index, {.error = std::move(source->error), .downloadFailed = true});
            return true;
        }
        batch.post(index, priority, [&, index, download = std::move(*source)]() mutable {
            checkStop(stop);
            const auto& cell = cells[index];
            const auto saved = sources.cacheDirectory / "noaa" / (cell + ".zip");
            if (warmOnly && !fs::is_regular_file(saved)) {
                return PreparationResult{};
            }
            // Stop with the batch or when the view no longer shows this cell.
            std::stop_source either;
            const std::stop_callback batchStop(stop, [&] { either.request_stop(); });
            std::optional<std::stop_callback<std::function<void()>>> cellStop;
            if (cancellation) cellStop.emplace(cancellation->token(cell), [&] { either.request_stop(); });
            const auto token = either.get_token();
            try {
                auto chart = loadNoaa(sources, compiler, cell, token, download.staged.get(), warmOnly);
                if (download.checked && download.refreshFailure.empty() && !token.stop_requested()) noteRefresh(saved);
                return PreparationResult{.chart = std::move(chart), .warmed = warmOnly,
                                         .refreshFailure = std::move(download.refreshFailure)};
            } catch (const std::exception& failure) {
                if (token.stop_requested()) {
                    if (!stop.stop_requested()) return PreparationResult{};
                    throw;
                }
                if (download.checked) noteRefresh(saved, failure.what());
                if (!download.staged || download.staged->archive == saved) throw;
                download.staged.reset(); // Release the source lock before opening the current generation.
                auto chart = loadNoaa(sources, compiler, cell, token, nullptr, warmOnly);
                return PreparationResult{.chart = std::move(chart), .warmed = warmOnly, .refreshFailure = failure.what()};
            }
        });
        return true;
    }, [&](std::size_t index, PreparationResult result) {
        if (cancellation && cancellation->cancelled(cells[index])) {
            // The view moved away; its chart is no longer wanted.
            result = {};
        } else if (result.error && !result.downloadFailed && !warmOnly && !sources.offline &&
            !sources.refresh && !retried[index]) {
            retried[index] = true;
            downloads.replace(index);
            return false;
        }
        if (sources.refreshStatus && (!result.refreshFailure.empty() || result.error)) {
            const auto saved = sources.cacheDirectory / "noaa" / (cells[index] + ".zip");
            const auto status = readRefreshStatus(saved);
            if (!status.failure.empty()) sources.refreshStatus(cells[index], status);
        }
        deliver(index, std::move(result));
        downloads.advance(++delivered);
        return true;
    });
}

} // namespace

void ChartLoader::prefetchLocal(const ChartSources& sources, const std::vector<const ChartInventoryCell*>& cells,
                                const std::function<void(Chart)>& onChart, std::stop_token stop) {
    if (cells.empty() || stop.stop_requested()) return;
    const auto& compiler = impl_->prepareCompiler(sources, stop, Priority::nearbyChart);
    prepareLocalCells(impl_->pool, compiler, cells, Priority::nearbyChart, stop, nullptr,
        [&](std::size_t, PreparationResult result) {
            if (result.chart && !stop.stop_requested()) onChart(std::move(*result.chart));
        });
}

void ChartLoader::prefetchNoaa(const ChartSources& sources, const std::vector<std::string>& cells,
                               const std::function<void(Chart)>& onChart, std::stop_token stop) {
    prepareNoaa(impl_->pool, sources, cells, stop, false, Priority::nearbyChart,
        [&](Priority priority) -> const ChartCompiler& {
            return impl_->prepareCompiler(sources, stop, priority);
        },
        [&](std::size_t, PreparationResult result) {
            if (result.chart && !stop.stop_requested()) onChart(std::move(*result.chart));
        });
}

void ChartLoader::warmNoaa(const ChartSources& sources, const std::vector<std::string>& cells,
                           const std::function<void(const std::string&)>& onWarmed, std::stop_token stop) {
    if (cells.empty() || stop.stop_requested()) return;
    if (!impl_->compiler && sources.offline && std::ranges::none_of(cells, [&](const auto& cell) {
        return fs::is_regular_file(sources.cacheDirectory / "noaa" / (cell + ".zip"));
    })) return;
    bool reportedFailure = false;
    prepareNoaa(impl_->pool, sources, cells, stop, true, Priority::nearbyChart,
        [&](Priority priority) -> const ChartCompiler& {
            return impl_->prepareCompiler(sources, stop, priority);
        },
        [&](std::size_t index, PreparationResult result) {
            if (result.error && !reportedFailure) {
                try {
                    std::rethrow_exception(result.error);
                } catch (const std::exception& failure) {
                    std::osyncstream(std::cerr) << "ENC preparation: " << failure.what() << '\n';
                    reportedFailure = true;
                }
            }
            if (result.warmed) onWarmed(cells[index]);
        });
}

void ChartLoader::stream(const ChartSources& sources, const std::function<void(Chart)>& onChart,
                         const std::function<void(LoadProgress)>& onProgress, std::stop_token stop,
                         CellCancellation* cancellation) {
    if (stop.stop_requested()) {
        return;
    }

    std::size_t failures = 0;
    std::vector<std::string> errors;
    auto attempt = [&](const auto& work) {
        if (!stop.stop_requested()) {
            try {
                work();
            } catch (const std::exception& error) {
                if (!stop.stop_requested()) {
                    ++failures;
                    constexpr std::size_t displayedErrors = 3;
                    if (errors.size() < displayedErrors) {
                        errors.emplace_back(error.what());
                    }
                }
            }
        }
    };
    auto progress = [&](std::size_t completed, std::size_t total, std::string label = {}) {
        if (onProgress && !stop.stop_requested()) {
            onProgress({completed, total, std::move(label)});
        }
    };

    std::vector<std::string> cells;
    std::set<std::string> seen;
    auto addCell = [&](std::string name) {
        if (seen.insert(name).second) {
            cells.push_back(std::move(name));
        }
    };
    for (const auto& name : sources.noaaCells) {
        attempt([&] { addCell(normalizeNoaaCell(name)); });
    }
    if (sources.area) {
        progress(0, 0, "Finding NOAA cells for this area");
        attempt([&] {
            const auto index = sources.cacheDirectory / "noaa" / "catalog-v1.txt";
            auto matches = withNoaaCatalogueRefresh(sources.cacheDirectory, sources.catalogueRefresh,
                sources.offline, stop, [&](bool refresh) {
                    refresh |= sources.refresh && sources.catalogueRefresh.manualSince == RefreshTime{};
                    if (!sources.areaView) {
                        return noaaCellsForArea(*sources.area, sources.cacheDirectory, refresh, sources.offline, stop);
                    }
                    auto viewport = *sources.areaView;
                    viewport.area = *sources.area;
                    return noaaCellsForViewport(viewport, sources.cacheDirectory, refresh, sources.offline, stop);
                }, [&](std::string) {
                    if (sources.refreshStatus) sources.refreshStatus("NOAA catalogue", readRefreshStatus(index));
                });
            if (matches.empty() && !stop.stop_requested()) {
                throw std::runtime_error("No NOAA ENC cells overlap the requested area");
            }
            for (auto& cell : matches) {
                addCell(std::move(cell));
            }
        });
    }

    std::set<fs::path> local;
    for (const auto& input : sources.localInputs) {
        attempt([&] {
            const auto found = listLocalChartInputs(input, stop);
            local.insert(found.begin(), found.end());
        });
    }
    const std::size_t total = cells.size() + local.size() + sources.localCells.size();
    std::size_t completed = 0;
    const auto ensureCompiler = [&](Priority priority) -> const ChartCompiler& {
        if (!impl_->compiler) progress(completed, total, "Preparing portrayal catalogue");
        return impl_->prepareCompiler(sources, stop, priority);
    };
    const auto publish = [&](PreparationResult result) {
        if (result.error) {
            attempt([&] { std::rethrow_exception(result.error); });
        } else if (result.chart && !stop.stop_requested()) {
            onChart(std::move(*result.chart));
        }
        ++completed;
    };
    if (!sources.localCells.empty() && !stop.stop_requested()) {
        const auto& compiler = ensureCompiler(Priority::visibleChart);
        progress(completed, total, sources.localCells.front()->cell);
        prepareLocalCells(impl_->pool, compiler, sources.localCells, Priority::visibleChart, stop, cancellation,
            [&](std::size_t index, PreparationResult result) {
                publish(std::move(result));
                if (index + 1 < sources.localCells.size()) progress(completed, total, sources.localCells[index + 1]->cell);
            });
    }
    if (!cells.empty() && !stop.stop_requested()) {
        prepareNoaa(impl_->pool, sources, cells, stop, false, Priority::visibleChart,
            [&](Priority priority) -> const ChartCompiler& {
                const auto& compiler = ensureCompiler(priority);
                progress(completed, total, cells.front());
                return compiler;
            },
            [&](std::size_t index, PreparationResult result) {
                publish(std::move(result));
                if (index + 1 < cells.size()) progress(completed, total, cells[index + 1]);
            }, cancellation);
    }
    const std::vector<fs::path> paths(local.begin(), local.end());
    for (std::size_t index = 0; index < paths.size() && !stop.stop_requested();) {
        const auto& compiler = ensureCompiler(Priority::visibleChart);
        const auto& path = paths[index];
        progress(completed, total, path.filename().string());
        if (path.extension() != ".000") {
            attempt([&] { streamLocalArchive(path, compiler, impl_->pool, onChart, stop); });
            ++completed;
            ++index;
            continue;
        }

        // A ZIP can contain many independent cells of its own. Orchestrate
        // each ZIP on the caller so it can use the same worker pool.
        const auto first = index;
        while (index < paths.size() && paths[index].extension() == ".000") ++index;
        const auto count = index - first;
        PreparationBatch batch(impl_->pool);
        batch.run(count, stop, [&](std::size_t offset) {
            batch.post(offset, Priority::visibleChart, [&, offset] {
                return PreparationResult{.chart = loadLocalCell(paths[first + offset], compiler, stop)};
            });
            return true;
        }, [&](std::size_t offset, PreparationResult result) {
            publish(std::move(result));
            if (offset + 1 < count) progress(completed, total, paths[first + offset + 1].filename().string());
            return true;
        });
    }
    if (stop.stop_requested()) {
        return;
    }
    progress(completed, total);
    if (failures != 0) {
        std::string message = std::to_string(failures) + " chart source(s) could not be prepared";
        for (const auto& error : errors) {
            message += "\n" + error;
        }
        throw std::runtime_error(message);
    }
}

} // namespace chart
