#pragma once

#include <string>
#include <string_view>

namespace chart::ui {

// Select once at startup, before starting any viewer workers.
void selectLanguage(std::string_view requested = "auto");
std::string_view language();
std::string tr(std::string_view english);
// Keeps a number, its sign and its unit in reading order inside Arabic or Persian text.
std::string isolate(std::string text);

} // namespace chart::ui
