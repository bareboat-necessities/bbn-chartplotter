#pragma once
#include <atomic>
#include <filesystem>
#include <iosfwd>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace bbn::packs {
using Acquire = void (*)(const std::string&, const std::filesystem::path&, std::ostream&, std::stop_token);
using EnsurePortrayal = std::function<void(const std::filesystem::path&, bool, std::stop_token)>;
void configure(std::filesystem::path directory, Acquire acquire, EnsurePortrayal ensure = {});
// Only for a person at a terminal.
struct Console {
    // Asks for consent after the NOAA agreement was displayed.
    std::function<bool()> agree;
    // Command that opens the viewer with these packs.
    std::string viewer;
};
int run(const std::vector<std::string>& args, std::ostream& out, const std::atomic_bool* cancel = nullptr,
        const Console& console = {});
}
