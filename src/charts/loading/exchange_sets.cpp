/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "charts/chart_inventory.hpp"
#include "charts/loading/detail.hpp"
#include "charts/supporting_text.hpp"
#include "downloader/catalogue_xml.hpp"
#include "enc/s101_updates.hpp"

#include <cctype>
#include <map>
#include <ranges>
#include <set>
#include <tuple>

// S-101 charts arrive as S-100 exchange sets. An update set holds only the
// update files, so a chart and its updates can lie in several folders or
// archives. Its files are collected in one directory of the cache. From there
// the chart is prepared like any other local cell.

namespace chart {

namespace chart_loading {
namespace {

std::string folded(std::string text) {
    std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    return text;
}

// What CATALOG.XML says about one dataset file.
struct CatalogueEntry {
    std::string name;
    std::string edition, update, issued;
    bool encrypted{};
    bool compressed{};
    bool found{};
};

struct ExchangeCatalogue {
    fs::path directory;
    std::map<std::string, CatalogueEntry, std::less<>> entries;
};

ExchangeCatalogue readExchangeCatalogue(const fs::path& path, const fs::path& scratch, std::stop_token stop) {
    ExchangeCatalogue catalogue{path.parent_path(), {}};
    const auto local = scratch / "CATALOG.XML";
    copyChartFile(path, local, stop);
    constexpr std::uint64_t maximumBytes = 64ULL << 20;
    std::optional<CatalogueEntry> entry;
    int entryDepth{};
    std::string field, product;
    readCatalogueXml(local, "S-100 exchange catalogue " + path.string(), maximumBytes, 64, stop,
                     [&](xmlTextReaderPtr reader, int type, int depth) {
        const auto name = catalogueXmlString(xmlTextReaderConstLocalName(reader));
        if (type == XML_READER_TYPE_ELEMENT) {
            if (name == "S100_DatasetDiscoveryMetadata") {
                entry.emplace();
                entryDepth = depth;
                product.clear();
            }
            // Repeated names deeper down describe other things.
            field = entry && (depth == entryDepth + 1 || name == "productIdentifier") ? std::string(name) : std::string{};
        } else if (type == XML_READER_TYPE_TEXT && entry && !field.empty()) {
            const std::string text(catalogueXmlString(xmlTextReaderConstValue(reader)));
            if (field == "fileName") entry->name = folded(text.substr(text.find_last_of("/\\") + 1));
            else if (field == "dataProtection") entry->encrypted = text == "true" || text == "1";
            else if (field == "compressionFlag") entry->compressed = text == "true" || text == "1";
            else if (field == "editionNumber") entry->edition = text;
            else if (field == "updateNumber") entry->update = text;
            else if (field == "issueDate") entry->issued = text;
            else if (field == "productIdentifier") product = text;
        } else if (type == XML_READER_TYPE_END_ELEMENT) {
            field.clear();
            if (entry && depth == entryDepth) {
                if (!entry->name.empty() && (product.empty() || product == "S-101")) {
                    auto key = entry->name;
                    catalogue.entries.insert_or_assign(std::move(key), std::move(*entry));
                }
                entry.reset();
            }
        }
    });
    return catalogue;
}

// Size and time tell an unchanged file on later starts.
void keepSourceTime(const fs::path& source, const fs::path& copy) {
    VSIStatBufL info{};
    if (VSIStatL(chart::platform::narrow(source).c_str(), &info) != 0) return;
    const auto now = std::chrono::system_clock::now();
    const auto age = now - std::chrono::system_clock::from_time_t(info.st_mtime);
    std::error_code ignored;
    fs::last_write_time(copy, fs::file_time_type::clock::now() - std::chrono::duration_cast<fs::file_time_type::duration>(age), ignored);
}

// Archives can give all files one time, so also compare what the files say they are.
bool sameFile(const S101File& source, const fs::path& cached) {
    VSIStatBufL a{}, b{};
    if (VSIStatL(chart::platform::narrow(source.path).c_str(), &a) != 0 || VSIStatL(chart::platform::narrow(cached).c_str(), &b) != 0 ||
        a.st_size != b.st_size || a.st_mtime != b.st_mtime) return false;
    const auto known = readS101File(cached);
    return std::tie(source.readable, source.edition, source.update, source.issued) ==
           std::tie(known.readable, known.edition, known.update, known.issued);
}

class ExchangeSets {
public:
    ExchangeSets(const fs::path& cacheDirectory, std::stop_token stop)
        : cache_(cacheDirectory), stop_(stop) {
        if (!cache_.empty()) fs::create_directories(directory());
    }

    // Takes the S-101 files of one folder or archive, named as GDAL paths in
    // sorted order, and passes on the other cells.
    template<class Other>
    void add(const std::vector<fs::path>& paths, bool archive, const Other& other) {
        if (cache_.empty()) {
            for (const auto& path : paths) if (path.extension() == ".000") other(path);
            return;
        }
        std::vector<ExchangeCatalogue> catalogues;
        for (const auto& path : paths) {
            if (!cataloguePath(path)) continue;
            try {
                const TemporaryDirectory scratch(directory());
                catalogues.push_back(readExchangeCatalogue(path, scratch.path(), stop_));
            } catch (const std::exception& failure) {
                checkStop(stop_);
                result.errors.emplace_back(failure.what());
            }
        }
        std::pair<fs::path, bool> stem;
        for (const auto& path : paths) {
            checkStop(stop_);
            if (isChartSupportFile(path) && !cataloguePath(path)) documents_.try_emplace(folded(path.filename().string()), path);
            if (!fileUpdateNumber(path)) continue;
            // Every chart in an archive is copied, so go by its standard name there.
            auto base = path;
            if (base.replace_extension(".000"); base != stem.first) {
                stem = {base, isS101FileName(base.stem().string()) || (!archive && isS101Cell(base))};
            }
            if (!stem.second) {
                if (path == base) other(path);
                continue;
            }
            auto& files = cells_[path.stem().string()]; // Without a usable file, the chart in the cache stays in use.
            const auto* listed = find(catalogues, path);
            if (listed && (listed->encrypted || listed->compressed)) {
                result.errors.push_back("S-101 chart " + path.string() + (listed->encrypted ?
                    " is encrypted. Encrypted charts are not supported" :
                    " is compressed inside its exchange set. Extract it first"));
                continue;
            }
            auto file = readS101File(path);
            if (listed && file.readable) compare(*listed, file);
            files.push_back(std::move(file));
        }
        for (const auto& catalogue : catalogues) {
            for (const auto& [name, entry] : catalogue.entries) {
                if (!entry.found) result.errors.push_back(name + " is listed in " + (catalogue.directory / "CATALOG.XML").string() + " but missing");
            }
        }
    }

    // One directory per chart. Its last good state stays when nothing newer fits.
    void publish() {
        for (auto& [cell, files] : cells_) {
            checkStop(stop_);
            if (files.empty() && !fs::is_regular_file(cachedBase(cell))) continue;
            try {
                result.sources.push_back(publish(cell, std::move(files)));
            } catch (const std::exception& failure) {
                checkStop(stop_);
                result.errors.emplace_back(failure.what());
            }
        }
    }

    LocalCharts result;

private:
    [[nodiscard]] fs::path directory() const { return cache_ / "s101-charts"; }
    [[nodiscard]] fs::path cachedBase(const std::string& cell) const { return directory() / cell / (cell + ".000"); }

    static bool cataloguePath(const fs::path& path) { return folded(path.filename().string()) == "CATALOG.XML"; }

    static CatalogueEntry* find(std::vector<ExchangeCatalogue>& catalogues, const fs::path& path) {
        const auto name = folded(path.filename().string());
        for (auto& catalogue : catalogues) {
            if (std::ranges::mismatch(catalogue.directory, path).in1 != catalogue.directory.end()) continue;
            const auto found = catalogue.entries.find(name);
            if (found == catalogue.entries.end()) continue;
            found->second.found = true;
            return &found->second;
        }
        return nullptr;
    }

    void compare(const CatalogueEntry& listed, const S101File& file) {
        auto issued = listed.issued;
        std::erase(issued, '-');
        const auto edition = updateNumber(listed.edition);
        const auto update = updateNumber(listed.update);
        const bool same = (!edition || *edition == file.edition) && (issued.empty() || issued == file.issued) &&
                          (!update || !file.edition || *update == file.update);
        if (!same) {
            result.warnings.push_back(file.path.string() + " differs from its catalogue entry. It contains edition " + std::to_string(file.edition) +
                             " update " + std::to_string(file.update) + " of " + file.issued);
        }
    }

    fs::path publish(const std::string& cell, std::vector<S101File> files) {
        const auto base = cachedBase(cell);
        const auto target = base.parent_path();
        const CacheLock lock(directory() / (cell + ".lock"), stop_);
        const auto supplied = files.size();
        for (auto& file : files) {
            if (!sameFile(file, target / storedName(base, file))) checkS101File(file, stop_);
        }
        checkStop(stop_);
        if (fs::is_regular_file(base)) std::ranges::move(s101Files(base), std::back_inserter(files));
        auto sequence = s101Sequence(files);
        if (sequence.files.empty()) {
            const auto damaged = std::ranges::find(files, false, &S101File::readable);
            throw std::runtime_error("S-101 chart " + cell + (damaged != files.end() ?
                " is encrypted or damaged. Encrypted charts are not supported" : " has updates but its base file is missing"));
        }
        for (const auto& file : files | std::views::take(supplied)) {
            if (file.number && file.readable && file.edition && file.edition < sequence.files.back().edition) {
                result.warnings.push_back("Update " + std::to_string(file.number) + " of " + cell + " belongs to edition " +
                                 std::to_string(file.edition) + ". Edition " + std::to_string(sequence.files.back().edition) + " is in use");
            }
        }
        // Waiting updates stay beside the chart until the missing one arrives.
        auto stored = sequence.files;
        std::ranges::copy_if(sequence.waiting, std::back_inserter(stored), &S101File::readable);
        store(stored, target, base);
        if (!sequence.problem.empty()) result.warnings.push_back(cell + ": " + sequence.problem);
        if (!sequence.cancelled) return base;
        InventoryStore(cache_ / "chart-inventory.sqlite").withdraw(localInventoryKey(cache_, base, {}), "Cancelled by its producer");
        throw CancelledChart(base, sequence.files.back());
    }

    static std::string storedName(const fs::path& base, const S101File& file) {
        return base.stem().string() + updateExtension(file.number);
    }

    void store(const std::vector<S101File>& files, const fs::path& target, const fs::path& base) {
        std::set<fs::path> wanted;
        std::map<std::string, fs::path> documents;
        const TemporaryDirectory staging(directory());
        for (const auto& file : files) {
            const auto stored = *wanted.insert(target / storedName(base, file)).first;
            if (file.path == stored || sameFile(file, stored)) continue;
            const auto copy = staging.path() / storedName(base, file);
            copyChartFile(file.path, copy, stop_);
            keepSourceTime(file.path, copy);
            if (!documents_.empty()) mentionedDocuments(copy, documents);
        }
        for (const auto& [document, source] : documents) copyChartFile(source, staging.path() / source.filename(), stop_);
        fs::create_directories(target);
        std::error_code ignored;
        for (const auto& entry : fs::directory_iterator(target)) {
            if (fileUpdateNumber(entry.path()) && !wanted.contains(entry.path())) fs::remove(entry.path(), ignored);
        }
        // The reader checks every file, so an interruption here leaves an older chart at worst.
        for (const auto& entry : fs::directory_iterator(staging.path())) fs::rename(entry.path(), target / entry.path().filename());
    }

    // File references are plain text in the attribute values.
    void mentionedDocuments(const fs::path& file, std::map<std::string, fs::path>& found) const {
        std::ifstream input(file, std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(input)), {});
        const auto part = [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '_' || c == '-'; };
        for (auto begin = bytes.begin(); begin != bytes.end();) {
            begin = std::ranges::find_if(begin, bytes.end(), part);
            const auto end = std::ranges::find_if_not(begin, bytes.end(), part);
            if (end - begin > 4 && std::find(begin, end, '.') != end) {
                if (const auto known = documents_.find(folded({begin, end})); known != documents_.end()) found.insert(*known);
            }
            begin = end;
        }
    }

    fs::path cache_;
    std::stop_token stop_;
    std::map<std::string, std::vector<S101File>> cells_;
    std::map<std::string, fs::path, std::less<>> documents_;
};

} // namespace
} // namespace chart_loading

LocalCharts findLocalCharts(std::span<const fs::path> inputs, const fs::path& cacheDirectory, std::stop_token stop) {
    chart_loading::ExchangeSets sets(cacheDirectory.empty() ? fs::path{} : fs::weakly_canonical(fs::absolute(cacheDirectory)), stop);
    std::set<fs::path> sources, archives;
    const auto attempt = [&](const auto& work) {
        chart_loading::checkStop(stop);
        try { work(); }
        catch (const std::exception& failure) {
            chart_loading::checkStop(stop);
            sets.result.errors.emplace_back(failure.what());
        }
    };
    const auto addArchive = [&](const fs::path& path) {
        if (!archives.insert(path).second) return;
        const auto root = fs::path("/vsizip/{" + path.string() + '}');
        std::vector<fs::path> members;
        for (const auto& file : readChartArchiveManifest(path, stop).files) {
            members.push_back(root / file.path);
        }
        sets.add(members, true, [&](const fs::path&) { sources.insert(path); });
    };
    for (const auto& input : inputs) {
        attempt([&] {
            const auto path = fs::canonical(input);
            std::vector<fs::path> files;
            if (fs::is_regular_file(path) && chartArchiveInput(path)) return addArchive(path);
            if (fs::is_regular_file(path) && path.extension() == ".000") {
                files.push_back(path);
                for (const auto update : updateNumbers(path)) {
                    auto file = path;
                    files.push_back(file.replace_extension(updateExtension(update)));
                }
            } else if (fs::is_directory(path)) {
                std::set<fs::path> found;
                bool charts = false;
                for (const auto& item : fs::recursive_directory_iterator(path)) {
                    chart_loading::checkStop(stop);
                    const auto& file = item.path();
                    const bool chart = chartArchiveInput(file) || fileUpdateNumber(file).has_value();
                    charts = charts || chart;
                    if ((chart || isChartSupportFile(file)) && item.is_regular_file()) found.insert(fs::canonical(file));
                }
                if (!charts) throw std::runtime_error("No ENC .000 files or ZIPs in " + path.string());
                files.assign(found.begin(), found.end());
            } else {
                throw std::runtime_error("Expected an ENC .000 file, ZIP, or directory: " + path.string());
            }
            for (const auto& file : files) if (chartArchiveInput(file)) attempt([&] { addArchive(file); });
            sets.add(files, false, [&](const fs::path& cell) { sources.insert(cell); });
        });
    }
    sets.publish();
    auto result = std::move(sets.result);
    sources.insert(result.sources.begin(), result.sources.end());
    result.sources.assign(sources.begin(), sources.end());
    for (const auto& warning : result.warnings) std::osyncstream(std::clog) << warning << '\n';
    return result;
}

} // namespace chart
