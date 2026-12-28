#include <chart_api/chart/language.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace chart::ui {
namespace {
using namespace std::string_view_literals;

#include "messages.inc"

struct PackLabel {
    std::string_view key;
    std::array<std::string_view, languages.size()> names;
};
#include "pack_labels.inc"

constexpr bool validCatalogue() {
    for (const auto& label : packLabels)
        for (auto name : label.names) if (name.empty()) return false;
    std::string_view previous;
    for (const auto& row : messages) {
        if (row.front() <= previous) return false;
        for (auto value : row) if (value.empty()) return false;
        previous = row.front();
    }
    return true;
}
static_assert(validCatalogue());

std::size_t selected = 0;

std::string systemLanguage() {
    for (auto name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
        if (const auto* value = std::getenv(name); value && *value) return value;
    }
#ifdef _WIN32
    wchar_t name[LOCALE_NAME_MAX_LENGTH]{};
    if (LCIDToLocaleName(MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT), name,
                         LOCALE_NAME_MAX_LENGTH, 0) && name[0] && name[1])
        return {static_cast<char>(name[0]), static_cast<char>(name[1])};
#endif
    return "en";
}
} // namespace

void selectLanguage(std::string_view requested) {
    const bool automatic = requested == "auto";
    const std::string system = automatic ? systemLanguage() : std::string{};
    const std::string_view locale = automatic ? std::string_view(system) : requested;
    std::string code(locale.substr(0, locale.find_first_of("-_.@")));
    for (auto& c : code) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    if (code == "no") code = "nb";
    const auto it = std::ranges::find(languages, code);
    if (it == languages.end() && !automatic)
        throw std::invalid_argument("Unsupported --language: " + std::string(requested));
    selected = it == languages.end() ? 0 : it - languages.begin();
}

std::string_view language() { return languages[selected]; }

std::string tr(std::string_view english) {
    if (!selected || english.empty()) return std::string(english);
    const auto it = std::ranges::lower_bound(messages, english, {}, [](const auto& row) { return row.front(); });
    return std::string(it != std::end(messages) && it->front() == english ? (*it)[selected] : english);
}

std::string packLabel(std::string_view key, std::string_view fallback) {
    const bool relief = key != "world-3d" && key.ends_with("-3d");
    if (relief) key.remove_suffix(3);
    const auto row = std::ranges::find(packLabels, key, &PackLabel::key);
    if (row == std::end(packLabels)) return std::string(fallback);

    // Several installed editions predate the Polish area hints. Keep local
    // place names searchable across languages, including on those editions.
    std::string_view places;
    if (key == "osea-europe-straits") places = "Gdańsk, Gdynia";
    if (key == "osea-europe-north-sea") places = "Szczecin, Świnoujście";
    if (key == "osea-europe-finland") places = "Mazury";
    if (key == "osea-europe-southeast") places = "Warszawa";
    if (!selected && !fallback.empty() && places.empty()) return std::string(fallback);
    std::string result(row->names[selected]);
    if (!places.empty()) {
        const auto location = packLabel("Poland", "Poland") + " (" + std::string(places) + ")";
        result = language() == "pl" ? location + " · " + result : result + " · " + location;
    }
    if (relief) result += " 3D";
    return result;
}

std::string isolate(std::string text) {
    const auto code = language();
    if (code != "ar" && code != "fa") return text;
    return "\u2066" + std::move(text) + "\u2069"; // Left-to-right isolate.
}
} // namespace chart::ui
