/*
  Copyright (c) 2026 Mikhail Grushinskiy

  Based on the CM93 support of OpenCPN, Copyright (C) 2010 by David S. Register
  and the OpenCPN developers, GPL-2.0-or-later. See NOTICE.md.
*/

#include "legacy_cm93v2/cm93.hpp"

#include "cache/cache_file.hpp"
#include "cache/cache_lock.hpp"
#include "cache/source_fingerprint.hpp"
#include "legacy_cm93v2/attributes.hpp"
#include "legacy_cm93v2/catalogue.hpp"
#include "legacy_cm93v2/grid.hpp"
#include "legacy_cm93v2/package.hpp"

#include <lzma.h>

#include <algorithm>
#include <atomic>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace chart {
namespace cm93 {
namespace {

namespace fs = std::filesystem;

// The files of a cell by part, which also is the order to draw them in.
using CellFiles = std::map<char, fs::path>;

struct DictionaryFiles {
    fs::path classes;    // CM93OBJ.DIC
    fs::path attributes; // ATTRLUT.DIC, which has more columns than CM93ATTR.DIC.
    fs::path basicAttributes;

    // Keeps the first file found of each kind.
    void consider(const fs::path& path) {
        auto name = path.filename().string();
        std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c); });
        const auto keep = [&](fs::path& file) {
            if (file.empty()) file = path;
        };
        if (name == "CM93OBJ.DIC") keep(classes);
        else if (name == "ATTRLUT.DIC") keep(attributes);
        else if (name == "CM93ATTR.DIC") keep(basicAttributes);
    }
    [[nodiscard]] bool complete() const { return !classes.empty() && !(attributes.empty() && basicAttributes.empty()); }
    [[nodiscard]] std::vector<fs::path> files() const {
        return {classes, attributes.empty() ? basicAttributes : attributes};
    }
};

struct Discovery {
    std::map<std::string, CellFiles> cells;
    DictionaryFiles dictionary;
};

void checkStop(std::stop_token stop) {
    if (stop.stop_requested()) throw std::runtime_error("CM93 import canceled");
}

Discovery discover(const fs::path& root, std::stop_token stop) {
    std::vector<fs::path> files;
    for (const auto& entry : fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied)) {
        checkStop(stop);
        std::error_code error;
        if (entry.is_regular_file(error)) files.push_back(entry.path());
    }
    // The file closest to the root wins, and a plain file over its .xz copy.
    std::ranges::sort(files, {}, [](const fs::path& path) {
        const auto file = cellFile(path);
        return std::tuple(std::distance(path.begin(), path.end()), file && file->compressed, path);
    });
    Discovery result;
    for (const auto& path : files) {
        if (auto file = cellFile(path)) result.cells[std::move(file->cell)].emplace(file->part, path);
        else result.dictionary.consider(path);
    }
    // The folder can be one part of a larger collection.
    for (auto folder = root; !result.dictionary.complete() && folder.has_relative_path(); folder = folder.parent_path()) {
        for (const auto& place : {folder.parent_path(), folder.parent_path() / "CM93ATTR"}) {
            std::error_code error;
            for (fs::directory_iterator entry(place, error), end; !error && entry != end; entry.increment(error)) {
                std::error_code status;
                if (entry->is_regular_file(status)) result.dictionary.consider(entry->path());
            }
        }
    }
    return result;
}

std::vector<std::uint8_t> decompress(const std::vector<std::uint8_t>& packed) {
    std::uint64_t memory = 128ULL << 20;
    std::size_t input{}, output{};
    std::vector<std::uint8_t> bytes(std::min(maxCellFileBytes, std::max<std::size_t>(64 * 1024, packed.size() * 4)));
    for (;;) {
        const auto status = lzma_stream_buffer_decode(&memory, LZMA_CONCATENATED, nullptr, packed.data(), &input, packed.size(),
                                                      bytes.data(), &output, bytes.size());
        if (status == LZMA_OK) break;
        if (status != LZMA_BUF_ERROR || bytes.size() >= maxCellFileBytes) throw DamagedCell("It cannot be decompressed");
        // The decoder starts over with a larger buffer.
        input = output = 0;
        bytes.resize(std::min(maxCellFileBytes, bytes.size() * 2));
    }
    bytes.resize(output);
    return bytes;
}

std::string_view textOf(const std::vector<std::uint8_t>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

Dictionary readDictionary(const DictionaryFiles& files) {
    if (!files.complete()) {
        throw std::runtime_error("The CM93 dictionaries CM93OBJ.DIC and ATTRLUT.DIC or CM93ATTR.DIC are missing");
    }
    constexpr std::size_t maxDictionaryBytes = 4U << 20;
    Dictionary dictionary;
    const auto paths = files.files();
    dictionary.readClasses(textOf(readWholeFile(paths[0], maxDictionaryBytes)));
    dictionary.readAttributes(textOf(readWholeFile(paths[1], maxDictionaryBytes)));
    if (!dictionary.complete()) throw std::runtime_error("The CM93 dictionaries in " + paths[0].parent_path().string() + " are empty");
    return dictionary;
}

class Importer {
public:
    Importer(Discovery discovery, const fs::path& cache, std::ostream& report, const Cm93ImportOptions& options,
             std::stop_token stop)
        : discovery_(std::move(discovery)), dictionary_(readDictionary(discovery_.dictionary)),
          options_(options), context_((options.applyOffsets ? "cm93-package-3 offsets\n" : "cm93-package-3\n") +
                                      fingerprintSources(discovery_.dictionary.files(), stop)), cache_(cache),
          catalogue_(providerCataloguePath(cache, ChartProvider::cm93)), report_(report), stop_(std::move(stop)),
          running_(catalogue_.parent_path() / "import.lock", stop_), installed_(openCatalogue(catalogue_, stop_)) {}

    Cm93ImportSummary run() {
        std::vector<const std::pair<const std::string, CellFiles>*> queue;
        for (const auto& cell : discovery_.cells) queue.push_back(&cell);
        fs::create_directories(catalogue_.parent_path() / "packages");
        auto workers = options_.workers ? options_.workers : std::max(1U, std::thread::hardware_concurrency());
        workers = std::min<unsigned>({workers, 16U, static_cast<unsigned>(queue.size())});

        std::atomic<std::size_t> next{};
        std::exception_ptr failure;
        const auto work = [&] {
            for (std::size_t index; (index = next++) < queue.size();) {
                try {
                    checkStop(stop_);
                    importCell(queue[index]->first, queue[index]->second);
                } catch (...) {
                    // A full disk or a canceled import ends the whole import.
                    const std::scoped_lock lock(mutex_);
                    if (!failure) failure = std::current_exception();
                    next = queue.size();
                }
                const std::scoped_lock lock(mutex_);
                constexpr std::size_t reportInterval = 1000;
                if (++finished_ % reportInterval == 0) report_ << "CM93 | " << finished_ << " of " << queue.size() << " cells" << std::endl;
            }
        };
        {
            std::vector<std::jthread> threads;
            for (unsigned i = 1; i < workers; ++i) threads.emplace_back(work);
            work();
        }
        // Packages written before a failure are valid. List them too.
        if (!current_.empty()) publish();
        if (failure) std::rethrow_exception(failure);
        return summary_;
    }

private:
    void importCell(const std::string& name, const CellFiles& files) {
        std::vector<fs::path> paths;
        for (const auto& [part, path] : files) paths.push_back(path);
        std::string version;
        try {
            version = fingerprintSources(paths, stop_, context_);
        } catch (const std::exception& error) {
            checkStop(stop_);
            return reject(name, error.what());
        }
        if (const auto known = installed_.find(name); known != installed_.end() && known->second.packageVersion == version) {
            std::error_code error;
            if (fs::file_size(providerPackagePath(cache_, known->second), error) == known->second.packageBytes && !error) {
                return finish(known->second, summary_.retained);
            }
        }

        Package package;
        package.cell = name;
        package.applyOffsets = options_.applyOffsets;
        CellDescription description;
        std::size_t objects{};
        std::string unreadable;
        for (const auto& [part, path] : files) {
            try {
                auto bytes = readWholeFile(path, maxCellFileBytes);
                if (cellFile(path)->compressed) bytes = decompress(bytes);
                const Cell cell(bytes, stop_);
                auto found = describe(cell, dictionary_, options_.applyOffsets);
                description.offset = std::max(description.offset, found.offset);
                description.coverage.insert(description.coverage.end(), found.coverage.begin(), found.coverage.end());
                description.issueDate = std::max(description.issueDate, found.issueDate);
                objects += cell.objects.size();
                addDefinitions(cell, package.dictionary);
                package.parts.push_back({part, std::move(bytes)});
            } catch (const std::exception& error) {
                checkStop(stop_);
                // Other files of the cell can still be used.
                unreadable += part;
                const std::scoped_lock lock(mutex_);
                report_ << path.string() << " | " << error.what() << std::endl;
            }
        }
        if (package.parts.empty()) return reject(name, "no readable file");
        if (!objects) return reject(name, "no chart objects");
        // The next import has to try the unreadable files again.
        if (!unreadable.empty()) version = fingerprintSources({}, stop_, version + " without " + unreadable);

        const auto offset = description.offset;
        auto cell = catalogueCell(name, std::move(description), std::move(version), 0);
        const auto target = providerPackagePath(cache_, cell);
        {
            // Do not replace a package while a chart is being prepared from it.
            std::optional<CacheLock> lock;
            if (fs::exists(target)) lock.emplace(target.string() + ".lock", stop_);
            writePackage(target, package);
        }
        cell.packageBytes = fs::file_size(target);
        if (offset > 0) {
            const std::scoped_lock lock(mutex_);
            ++summary_.withOffsets;
            summary_.largestOffset = std::max(summary_.largestOffset, offset);
        }
        finish(std::move(cell), summary_.imported);
    }

    // Copies the dictionary entries that the cell uses.
    void addDefinitions(const Cell& cell, Dictionary& target) const {
        for (const auto& object : cell.objects) {
            target.classes[object.classNumber] = dictionary_.classes[object.classNumber];
            readAttributes(object, dictionary_, [&](std::uint8_t number, const AttributeValue&) {
                if (target.attributes[number].name.empty()) target.attributes[number] = dictionary_.attributes[number];
            });
        }
    }

    void finish(ProviderCell cell, std::size_t& count) {
        const std::scoped_lock lock(mutex_);
        ++count;
        auto name = cell.cell;
        current_.insert_or_assign(std::move(name), std::move(cell));
    }

    void reject(const std::string& name, std::string_view reason) {
        const std::scoped_lock lock(mutex_);
        ++summary_.rejected;
        report_ << name << " | rejected, " << reason << std::endl;
    }

    void publish() {
        auto merged = installed_;
        for (auto& [name, cell] : current_) merged.insert_or_assign(name, std::move(cell));
        writeCatalogue(catalogue_, merged);
        indexProviderCatalogue(ChartProvider::cm93, cache_, {});
    }

    const Discovery discovery_;
    const Dictionary dictionary_;
    const Cm93ImportOptions options_;
    const std::string context_;
    const fs::path cache_, catalogue_;
    std::ostream& report_;
    const std::stop_token stop_;
    // One import at a time, so that the catalogue describes the stored packages.
    const CacheLock running_;
    const Catalogue installed_;

    std::mutex mutex_; // For everything below and the report.
    Catalogue current_;
    Cm93ImportSummary summary_;
    std::size_t finished_{};
};

} // namespace
} // namespace cm93

Cm93ImportSummary importCm93Charts(const std::filesystem::path& folder, const std::filesystem::path& cache,
                                   std::ostream& report, const Cm93ImportOptions& options, std::stop_token stop) {
    const auto root = std::filesystem::canonical(folder);
    if (!std::filesystem::is_directory(root)) throw std::runtime_error("Expected a CM93 folder: " + root.string());
    auto discovery = cm93::discover(root, stop);
    if (discovery.cells.empty()) throw std::runtime_error("No CM93 cells in " + root.string());
    return cm93::Importer(std::move(discovery), cache, report, options, std::move(stop)).run();
}

bool hasCm93Charts(const std::filesystem::path& cache) {
    std::error_code ignored;
    return std::filesystem::is_regular_file(providerCataloguePath(cache, ChartProvider::cm93), ignored);
}

} // namespace chart
