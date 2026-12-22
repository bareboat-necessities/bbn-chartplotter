#pragma once
#include "hydro/hydro.hpp"
#include <functional>

struct sqlite3;
namespace chart::hydro {
std::string fetchProduct(const std::filesystem::path& dir, const std::string& url, std::stop_token stop);
using EventFetch = std::function<std::string(const std::string&)>;
std::vector<Event> forecastEvents(const Station&, Time now, unsigned days, const EventFetch&);
void supplement(sqlite3* db, const std::filesystem::path& dir, std::int64_t station,
                Series& s, Request request, Time now, std::stop_token stop, bool observations = true);
}
