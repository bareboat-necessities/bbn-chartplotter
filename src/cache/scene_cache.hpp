/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#pragma once

#include "portrayal/scene.hpp"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace chart {

std::string scene_cache_key(std::span<const std::filesystem::path> cells, std::string_view portrayal_version);
std::optional<RenderScene> read_scene_cache(const std::filesystem::path& file);
void write_scene_cache(const std::filesystem::path& file, const RenderScene& scene);

} // namespace chart
