#include <chart_api/chart/language.hpp>

#include <cstdlib>
#include <stdexcept>

using namespace chart::ui;

void check(bool ok) {
    if (!ok) throw std::runtime_error("Viewer language check failed");
}

int main() {
    check(language() == "en");
    for (auto code : {"en", "es", "fr", "ru", "de", "pt", "it", "nl", "nb", "sv", "fi", "ja",
                      "ko", "pl", "uk", "tr", "ar", "el", "zh", "fa", "sr", "cs", "ro", "hu"}) {
        selectLanguage(code);
        check(language() == code);
        check((tr("Make route")=="Make route")== (language()=="en"));
        check((tr("Start guidance")=="Start guidance")== (language()=="en"));
        check((tr("Maximum 32 via points") == "Maximum 32 via points") == (language() == "en"));
        check((tr("Arrival confirmation unavailable") == "Arrival confirmation unavailable") == (language() == "en"));
        check(packLabel("future-chart", "Publisher") == "Publisher");
        check(packLabel("osea-europe-straits", "").find("Gdańsk") != std::string::npos);
        check(packLabel("osea-europe-straits-3d", "") == packLabel("osea-europe-straits", "") + " 3D");
        check(!packLabel("world-3d", "").empty());
        check((tr("Layers") == "Layers") == (language() == "en"));
        check((tr("Look ahead") == "Look ahead") == (language() == "en"));
        for (auto label : {"Tap the chart", "Enter the length. The rest is estimated.", "Estimated. Check before use.",
                           "Antenna elevation", "Above waterline", "Below waterline", "Coordinate grid", "Coordinate frame"})
            check((tr(label) == label) == (language() == "en"));
        check(tr("US5PORT1") == "US5PORT1" && tr("").empty());
    }
    selectLanguage("pl_PL");
    check(packLabel("Europe", "Europe") == "Europa");
    check(packLabel("osea-europe-north-sea", "Old title").find("Polska (Szczecin") != std::string::npos);
    check(packLabel("osea-japan", "Japan") == "Japonia i okoliczne wody");
    selectLanguage("de");
    check(tr("Back") == "Zurück" && tr("Reset") == "Zurücksetzen");
    selectLanguage("PT-br");
    check(tr("Layers") == "Camadas");
    selectLanguage("no_NO.UTF-8");
    check(language() == "nb");
    selectLanguage("fa_IR");
    check(tr("Layers") == "لایه‌ها");
    selectLanguage("zh-Hans-CN");
    check(tr("Layers") == "图层");
    try {
        selectLanguage("xx");
        return 1;
    } catch (const std::invalid_argument&) {
        check(language() == "zh");
    }
#ifndef _WIN32
    setenv("LANG", "es_ES.UTF-8", 1);
    setenv("LC_MESSAGES", "ja_JP", 1);
    setenv("LC_ALL", "C.UTF-8", 1);
    selectLanguage();
    check(language() == "en");
    unsetenv("LC_ALL");
    selectLanguage();
    check(tr("Apply") == "適用");
    unsetenv("LC_MESSAGES");
    selectLanguage();
    check(tr("Apply") == "Aplicar");
#endif
}
