#pragma once
#include "facade/include/bbn/chart/console.hpp"
#include <atomic>
#include <filesystem>
#include <iosfwd>
#include <functional>
#include <stop_token>
#include <string>
#include <vector>

namespace bbn::packs {
using Acquire = void (*)(const std::string&, const std::filesystem::path&, std::ostream&, std::stop_token);
inline constexpr char portrayalBundleName[] = "Signed101_PC_2.1.0.zip";
using EnsurePortrayal = std::function<void(const std::filesystem::path&, bool, std::stop_token)>;
void configure(std::filesystem::path directory, Acquire acquire, EnsurePortrayal ensure = {});
using Console = bbn::chart::PackConsole;
int run(const std::vector<std::string>& args, std::ostream& out, const std::atomic_bool* cancel = nullptr,
        const Console& console = {});
}
