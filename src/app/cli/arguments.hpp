#pragma once
#include <bbn/chart/processing.hpp>
namespace chart::app::cli {
extern const std::string_view usage;
bbn::chart::JobRequest parse(int argc, char** argv);
} // namespace chart::app::cli
