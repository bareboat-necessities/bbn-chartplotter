#pragma once

#include <string>
#include <string_view>

namespace chart::ui {

// Select once at startup, before starting any viewer workers.
void selectLanguage(std::string_view requested = "auto");
std::string_view language();
std::string tr(std::string_view english);
// Resolve a collection heading or pack ID at display time. Unknown products
// retain the publisher's title, including on offline media.
std::string packLabel(std::string_view key, std::string_view fallback);
// Keeps a number, its sign and its unit in reading order inside Arabic or Persian text.
std::string isolate(std::string text);

} // namespace chart::ui
