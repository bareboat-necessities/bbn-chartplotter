#pragma once
#include <chart_api/chart/processing.hpp>
namespace chart::app::cli {
extern const std::string_view usage;
chart_api::chart::JobRequest parse(int argc, char** argv);
} // namespace chart::app::cli
