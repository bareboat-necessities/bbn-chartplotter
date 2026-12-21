#pragma once
#include "hydro/hydro.hpp"

struct sqlite3;
namespace chart::hydro {
std::string fetchProduct(const std::filesystem::path& dir, const std::string& url, std::stop_token stop);
void supplement(sqlite3* db, const std::filesystem::path& dir, std::int64_t station,
                Series& s, Request request, Time now, std::stop_token stop, bool observations = true);
}
