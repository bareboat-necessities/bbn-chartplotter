/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_updates.hpp"

#include "enc/iso8211.hpp"

#include <algorithm>
#include <array>
#include <optional>
#include <tuple>

namespace chart {
namespace {

// Dense charts have records of about 20 KiB.
constexpr std::size_t recordBytes = 16 * 1024 * 1024;

// The identification field holds text subfields after its record number.
bool readIdentification(std::string_view field, S101File& file) {
    if (field.size() < 5) return false;
    field.remove_prefix(5);
    enum { encoding, encodingEdition, product, productEdition, profile, name, title, dateAndLanguage, abstract, edition, count };
    std::array<std::string_view, count> texts;
    for (auto& text : texts) {
        const auto end = field.find('\x1f');
        if (end == field.npos) return false;
        text = field.substr(0, end);
        field.remove_prefix(end + 1);
    }
    if (texts[product].find("S-101") == std::string_view::npos || texts[dateAndLanguage].size() < 8) return false;
    file.issued = texts[dateAndLanguage].substr(0, 8);
    const auto separator = texts[edition].find('.');
    const auto main = updateNumber(texts[edition].substr(0, separator));
    const auto update = separator == std::string_view::npos ? std::optional(file.number) : updateNumber(texts[edition].substr(separator + 1));
    if (!main || !update) return false;
    file.edition = *main;
    file.update = *update;
    return true;
}

} // namespace

void checkS101File(S101File& file, std::stop_token stop) {
    if (!file.readable) return;
    try {
        Iso8211Records records(file.path, recordBytes);
        while (!stop.stop_requested() && records.next()) {}
    } catch (const std::runtime_error&) {
        file.readable = false;
    }
}

S101File readS101File(const std::filesystem::path& path) {
    S101File file{.path = path, .number = fileUpdateNumber(path).value_or(0), .issued = {}};
    try {
        Iso8211Records records(path, recordBytes);
        if (!records.next() || records.type() != 'L') return file;
        file.testLayout = records.record().find('{') != std::string_view::npos;
        while (!file.readable && records.next()) {
            bool found = false;
            records.fields([&](std::string_view tag, std::string_view value) {
                if (tag != "DSID") return;
                found = true;
                file.readable = readIdentification(value, file);
            });
            if (!found) break;
        }
    } catch (const std::runtime_error&) {
        file.readable = false;
    }
    return file;
}

std::vector<S101File> s101Files(const std::filesystem::path& base) {
    std::vector<S101File> files{readS101File(base)};
    for (const auto update : updateNumbers(base)) {
        auto path = base;
        files.push_back(readS101File(path.replace_extension(updateExtension(update))));
    }
    return files;
}

S101Sequence s101Sequence(std::vector<S101File> files) {
    const auto position = [](const S101File& file) { return std::tie(file.edition, file.update); };
    S101Sequence best;
    for (const auto& base : files) {
        if (base.number || !base.readable || !base.edition) continue;
        S101Sequence chart{{base}, {}, {}, false};
        for (;;) {
            const auto& last = chart.files.back();
            const auto next = std::ranges::find_if(files, [&](const S101File& file) {
                return file.readable && file.number == last.update + 1 && file.issued >= last.issued &&
                       (!file.edition || position(file) == std::tuple(last.edition, last.update + 1));
            });
            if (next == files.end()) break;
            chart.files.push_back(*next);
            chart.cancelled = !next->edition;
            if (chart.cancelled) break;
        }
        const auto rank = [&](const S101Sequence& sequence) {
            const auto& first = sequence.files.front();
            const auto last = first.update + sequence.files.size() - 1;
            return std::tuple(first.edition, last, sequence.files.back().issued);
        };
        if (best.files.empty() || rank(chart) > rank(best)) best = std::move(chart);
    }
    if (best.files.empty() || best.cancelled) return best;

    const auto& last = best.files.back();
    for (const auto& file : files) {
        if (!file.number && !file.readable) {
            best.problem = "A base file is damaged or encrypted and was left out";
            return best;
        }
        if (file.edition > last.edition) {
            best.problem = "Edition " + std::to_string(file.edition) + " is available but its base file is missing";
            return best;
        }
        const bool sameEdition = !file.readable || !file.edition || file.edition == last.edition;
        if (file.number > last.update && sameEdition) best.waiting.push_back(file);
    }
    if (best.waiting.empty()) return best;
    std::ranges::stable_sort(best.waiting, {}, &S101File::number);
    const auto repeated = std::ranges::unique(best.waiting, {}, &S101File::number);
    best.waiting.erase(repeated.begin(), repeated.end());
    const auto& next = best.waiting.front();
    const auto refused = (best.waiting.size() > 1 ? "Updates from " : "Update ") + std::to_string(next.number) + " cannot be applied";
    if (next.number != last.update + 1) {
        best.problem = "Update " + std::to_string(last.update + 1) + " is missing. " + refused;
    } else if (!next.readable) {
        best.problem = refused + ". The file is damaged or encrypted";
    } else if (next.issued < last.issued) {
        best.problem = refused + ". It is older than the chart";
    } else {
        best.problem = refused + ". The file has another number inside";
    }
    return best;
}

bool isS101FileName(std::string_view stem) {
    const auto alphanumeric = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); };
    return stem.size() > 7 && stem.starts_with("101") && std::ranges::all_of(stem.substr(3, 4), alphanumeric);
}

std::string s57CellName(std::string_view s101Name) {
    const auto producer = s101Name.substr(3, 2);
    const auto cell = s101Name.substr(7);
    return cell.starts_with(producer) ? std::string(cell) : std::string(producer) + std::string(cell);
}

CancelledChart::CancelledChart(const std::filesystem::path& base, const S101File& cancellation)
    : std::runtime_error("Chart " + base.stem().string() + " was cancelled by its producer on " + cancellation.issued.substr(0, 4) + '-' +
                         cancellation.issued.substr(4, 2) + '-' + cancellation.issued.substr(6)) {}

} // namespace chart
