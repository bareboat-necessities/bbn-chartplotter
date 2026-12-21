#pragma once
#include <atomic>
#include <filesystem>
#include <iosfwd>
#include <stop_token>
#include <string>
#include <vector>

namespace bbn::packs {
using Acquire = void (*)(const std::string&, const std::filesystem::path&, std::ostream&, std::stop_token);
void configure(std::filesystem::path directory, Acquire acquire);
int run(const std::vector<std::string>& args, std::ostream& out, const std::atomic_bool* cancel = nullptr);
}
