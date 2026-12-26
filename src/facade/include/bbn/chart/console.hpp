#pragma once
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <string>
#include <vector>
namespace bbn::chart {
// Only for a person at a terminal.
struct PackConsole {
    // Asks for consent after the NOAA agreement was displayed.
    std::function<bool()> agree;
    // Command that opens the viewer with these packs.
    std::string viewer;
};

void initializeRuntime();
bool interactiveConsole();
// Compatibility entry point for terminal formatting and consent. Embedded
// applications use typed PackRequest and PackReport through Storage.
int packCommand(const std::filesystem::path& cache, const std::filesystem::path& root,
                const std::vector<std::string>& args, std::ostream& output, const PackConsole& console);
} // namespace bbn::chart
