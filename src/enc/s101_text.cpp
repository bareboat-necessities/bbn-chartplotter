/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "enc/s101_text.hpp"

#include "enc/s101_vocabulary.hpp"

#include <algorithm>
#include <charconv>
#include <functional>
#include <iterator>
#include <ranges>
#include <utility>

namespace chart {

std::vector<LanguageText> languageTexts(std::span<const FeatureAttribute> attributes, std::string_view container,
                                        std::string_view part) {
    std::vector<LanguageText> texts;
    std::vector<std::string_view> items; // GDAL can interleave the fields of several entries.
    for (const auto& field : attributes) {
        const std::string_view code = field.code;
        if (!code.starts_with(container)) continue;
        const auto dot = code.find('.', container.size());
        if (dot == code.npos || (dot != container.size() && code[container.size()] != '[')) continue;
        const auto item = std::ranges::find(items, code.substr(0, dot)) - items.begin();
        if (item == std::ssize(items)) {
            items.push_back(code.substr(0, dot));
            texts.emplace_back();
        }
        auto& entry = texts[item];
        const auto name = code.substr(dot + 1);
        if (const auto* text = std::get_if<std::string>(&field.value())) {
            if (name == part) entry.text = *text;
            if (name == "language") entry.language = *text;
        } else if (const auto* usage = std::get_if<std::int64_t>(&field.value()); usage && name == "nameUsage") {
            entry.usage = static_cast<int>(*usage);
        }
    }
    std::erase_if(texts, [](const LanguageText& entry) { return entry.text.empty(); });
    return texts;
}

std::string_view displayedName(std::span<const FeatureAttribute> attributes, std::string_view language) {
    // S-101 Annex A §2.5.8. A name without a usage is not for display.
    std::string_view fallback;
    for (const auto& name : languageTexts(attributes, "featureName", "name")) {
        if (name.usage != 1 && name.usage != 2) continue;
        if (!language.empty() && name.language == language) return name.text;
        if (name.usage == 1 && fallback.empty()) fallback = name.text;
    }
    return fallback;
}

namespace {

// The entry in the wanted language, then in English, then the first one.
template<class Entries, class Language>
auto preferredEntry(Entries&& entries, std::string_view wanted, Language language) {
    auto found = std::ranges::find(entries, wanted, language);
    if (found == entries.end()) found = std::ranges::find(entries, std::string_view("eng"), language);
    return found == entries.end() ? entries.begin() : found;
}

// "information[2].text" has the entry "information[2]" of "information".
std::string_view entryOf(std::string_view code) { return code.substr(0, code.find('.')); }
std::string_view containerOf(std::string_view code) { return code.substr(0, code.find_first_of(".[")); }

std::string inWords(std::string_view path) {
    std::string words;
    for (std::size_t index = 0; index < path.size(); ++index) {
        const char c = path[index];
        if (c == '[') {
            index = std::min(path.find(']', index), path.size());
        } else if (c >= 'A' && c <= 'Z') {
            if (!words.empty() && words.back() != ' ') words += ' ';
            words += static_cast<char>(c - 'A' + 'a');
        } else {
            words += c == '.' ? ' ' : c;
        }
    }
    return words;
}

constexpr std::string_view extensionPrefix = "osea:";

// OSEA adds attributes that S-101 lacks. Name them without the namespace, the
// key of an information record or the repeated name of a notice board.
std::string plainCode(std::string_view code) {
    constexpr std::string_view information = "osea:information.", inside = ".attributes.";
    if (const auto body = code.find(inside); code.starts_with(information) && body != std::string_view::npos) {
        const auto key = code.substr(information.size(), body - information.size());
        return std::string(key.substr(key.rfind('/') + 1)) + '.' + std::string(code.substr(body + inside.size()));
    }
    std::string plain;
    while (!code.empty()) {
        const auto end = std::min(code.find('.'), code.size());
        auto part = code.substr(0, end);
        code.remove_prefix(std::min(end + 1, code.size()));
        if (part.starts_with(extensionPrefix)) part.remove_prefix(extensionPrefix.size());
        if (!plain.empty()) {
            plain += '.';
            if (constexpr std::string_view notice = "notice"; part.starts_with(notice) && part.size() > notice.size()) {
                part.remove_prefix(notice.size());
            }
        }
        plain += part;
    }
    return plain;
}

std::string valueInWords(const FeatureAttribute& field) {
    const std::string_view code = field.code;
    auto name = code.substr(code.rfind('.') + 1);
    name = name.substr(0, name.find('['));
    const auto listed = [&](std::int64_t value) {
        const auto label = listedValue(name, value);
        return label.empty() ? std::to_string(value) : std::string(label);
    };
    const auto join = [](const auto& values, const auto& words) {
        std::string text;
        for (const auto& value : values) text += (text.empty() ? "" : ", ") + words(value);
        return text;
    };
    // S-57 keeps its codes as text.
    const auto words = [&](const std::string& text) {
        std::int64_t value{};
        const auto end = text.data() + text.size();
        const auto [last, error] = std::from_chars(text.data(), end, value);
        const auto label = error == std::errc{} && last == end ? listedValue(name, value) : std::string_view{};
        return label.empty() ? text : std::string(label);
    };
    if (const auto* value = std::get_if<std::int64_t>(&field.value())) return listed(*value);
    if (const auto* values = std::get_if<std::vector<std::int64_t>>(&field.value())) return join(*values, listed);
    // The words of an extension are identifiers, such as no_anchoring.
    const bool identifiers = name.starts_with(extensionPrefix);
    const auto spaced = [&](std::string text) {
        if (identifiers) std::ranges::replace(text, '_', ' ');
        return text;
    };
    if (const auto* values = std::get_if<std::vector<std::string>>(&field.value()))
        return join(*values, [&](const auto& text) { return spaced(words(text)); });
    return spaced(words(attributeText(field.value())));
}

std::string_view unitOf(std::string_view code) {
    return code.starts_with("osea:maximum") && code != "osea:maximumStay" ? " m" : "";
}

} // namespace

std::string_view preferredText(std::span<const LanguageText> texts, std::string_view language) {
    return texts.empty() ? std::string_view{} : preferredEntry(texts, language, &LanguageText::language)->text;
}

std::vector<FeatureAttribute> inPreferredLanguage(std::span<const FeatureAttribute> attributes, std::string_view language) {
    struct Entry {
        std::string_view name;
        std::string_view language{"eng"};
    };
    std::vector<Entry> entries;
    const auto entry = [&](std::string_view code) {
        return std::ranges::find(entries, entryOf(code), &Entry::name);
    };
    for (const auto& field : attributes) {
        const std::string_view code = field.code;
        auto found = entry(code);
        if (found == entries.end()) found = entries.insert(entries.end(), {entryOf(code)});
        const auto* text = std::get_if<std::string>(&field.value());
        if (text && code.substr(found->name.size()) == ".language") found->language = *text;
    }
    std::vector<FeatureAttribute> result;
    for (const auto& field : attributes) {
        const auto container = containerOf(field.code.text());
        auto alternatives = entries | std::views::filter([&](const Entry& other) { return containerOf(other.name) == container; });
        if (entry(field.code.text())->language == preferredEntry(alternatives, language, &Entry::language)->language) {
            result.push_back(field);
        }
    }
    return result;
}

std::vector<std::string> describeRecord(std::span<const FeatureAttribute> attributes, std::string_view language) {
    std::vector<std::string> lines;
    std::vector<std::string> entries; // GDAL can interleave the fields of several entries.
    for (const auto& field : inPreferredLanguage(attributes, language)) {
        auto value = valueInWords(field);
        value += value.empty() ? "" : unitOf(field.code.text());
        const auto plain = plainCode(field.code.text());
        const std::string_view code = plain;
        if (value.empty() || code.ends_with(".language")) continue;
        const auto entry = entryOf(code);
        auto index = std::ranges::find(entries, entry) - entries.begin();
        if (index == std::ssize(entries) || entry == code) {
            index = std::ssize(entries);
            entries.emplace_back(entry);
            lines.push_back(inWords(containerOf(code)) + ": ");
        } else {
            lines[index] += ", ";
        }
        const auto part = code.substr(std::min(entry.size() + 1, code.size()));
        if (!part.empty() && part != "text" && part != "name") lines[index] += inWords(part) + ' ';
        lines[index] += value;
    }
    return lines;
}

std::string readableType(std::string_view type) {
    if (!type.starts_with(extensionPrefix)) return std::string(type);
    auto words = inWords(type.substr(extensionPrefix.size()));
    if (!words.empty() && words.front() >= 'a' && words.front() <= 'z') words.front() -= 'a' - 'A';
    return words;
}

std::string_view s101Language(std::string_view interfaceLanguage) {
    static constexpr std::pair<std::string_view, std::string_view> codes[]{
        {"en", "eng"}, {"es", "spa"}, {"fr", "fra"}, {"ru", "rus"}, {"de", "deu"}, {"pt", "por"}, {"it", "ita"},
        {"nl", "nld"}, {"nb", "nor"}, {"sv", "swe"}, {"fi", "fin"}, {"ja", "jpn"}, {"ko", "kor"}, {"pl", "pol"},
        {"uk", "ukr"}, {"tr", "tur"}, {"ar", "ara"}, {"el", "ell"}, {"zh", "zho"}, {"fa", "fas"}, {"sr", "srp"},
        {"cs", "ces"}, {"ro", "ron"}, {"hu", "hun"},
    };
    const auto found = std::ranges::find(codes, interfaceLanguage, &std::pair<std::string_view, std::string_view>::first);
    return found == std::end(codes) ? std::string_view("eng") : found->second;
}

bool isS101TestEdition(const DatasetMetadata& metadata) {
    if (metadata.standard != EncStandard::s101) return false;
    const auto* edition = featureAttribute(metadata.sourceAttributes, "PRODUCT_EDITION");
    const auto text = edition ? attributeText(*edition) : std::string{};
    return text.starts_with("0.") || text.starts_with("1.") || text == "1";
}

std::string s101ChartWarning(const DatasetMetadata& metadata) {
    if (metadata.standard != EncStandard::s101) return {};
    std::string text;
    const auto add = [&](const std::string& part) { text += (text.empty() ? "" : ". ") + part; };
    const auto value = [&](std::string_view code) {
        const auto* field = featureAttribute(metadata.sourceAttributes, code);
        return field ? attributeText(*field) : std::string{};
    };
    if (isS101TestEdition(metadata)) add("Test data of edition " + value("PRODUCT_EDITION"));
    if (const auto problem = value(s101UpdateProblem); !problem.empty()) add(problem);
    // Layouts of another edition leave this empty.
    if (const auto names = value(s101RelaxedNames); !names.empty()) add("Not in the feature catalogue: " + names);
    return text;
}

} // namespace chart
