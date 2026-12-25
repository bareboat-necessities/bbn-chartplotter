/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "legacy_cm93v2/package.hpp"

#include "cache/cache_file.hpp"
#include "legacy_cm93v2/grid.hpp"
#include "serde/binary.hpp"
#include "util/zstd_codec.hpp"

#include <algorithm>
#include <ranges>
#include <stdexcept>
#include <string_view>

namespace chart::cm93 {
namespace {

constexpr std::string_view signature{"BBNCM93\2", 8};
constexpr std::size_t maxPayloadBytes = 256U << 20;
constexpr std::size_t maxPackageBytes = signature.size() + sizeof(std::uint32_t) + maxPayloadBytes;

} // namespace

void writePackage(const std::filesystem::path& path, const Package& package) {
    serde::Writer payload(maxPayloadBytes);
    payload.text(package.cell);
    payload.byte(package.applyOffsets);
    const auto& [classes, attributes] = package.dictionary;
    payload.count(static_cast<std::uint64_t>(std::ranges::count_if(classes, [](const auto& name) { return !name.empty(); })));
    for (std::size_t number = 0; number < classes.size(); ++number) {
        if (classes[number].empty()) continue;
        payload.byte(static_cast<std::uint8_t>(number));
        payload.text(classes[number]);
    }
    payload.count(static_cast<std::uint64_t>(std::ranges::count_if(attributes, [](const auto& item) { return !item.name.empty(); })));
    for (std::size_t number = 0; number < attributes.size(); ++number) {
        if (attributes[number].name.empty()) continue;
        payload.byte(static_cast<std::uint8_t>(number));
        payload.byte(static_cast<std::uint8_t>(attributes[number].type));
        payload.text(attributes[number].name);
    }
    payload.count(package.parts.size());
    for (const auto& part : package.parts) {
        payload.byte(static_cast<std::uint8_t>(part.name));
        payload.bytes(part.bytes);
    }
    serde::Buffer head(signature.begin(), signature.end());
    serde::append(head, static_cast<std::uint32_t>(payload.data().size()));
    publishFile(path, {head, zstdCompress(payload.data())});
}

Package readPackage(const std::filesystem::path& path) try {
    const auto file = readWholeFile(path, maxPackageBytes);
    serde::Reader container(file);
    if (!std::ranges::equal(container.take(signature.size()), signature | std::views::transform([](char c) {
        return static_cast<std::uint8_t>(c);
    }))) serde::invalid();
    const auto size = container.fixed<std::uint32_t>();
    if (size > maxPayloadBytes) serde::invalid();
    const auto payload = zstdDecompress(container.remaining(), size);
    serde::Reader input(payload);
    Package package;
    package.cell = input.text();
    if (!cellScale(package.cell)) serde::invalid();
    package.applyOffsets = input.byte() != 0;
    for (auto left = input.count(); left != 0; --left) {
        const auto number = input.byte();
        package.dictionary.classes[number] = input.text();
    }
    for (auto left = input.count(); left != 0; --left) {
        auto& attribute = package.dictionary.attributes[input.byte()];
        attribute.type = static_cast<ValueType>(input.byte());
        attribute.name = input.text();
    }
    for (auto left = input.count(); left != 0; --left) {
        auto& part = package.parts.emplace_back();
        part.name = static_cast<char>(input.byte());
        const auto bytes = input.bytes();
        part.bytes.assign(bytes.begin(), bytes.end());
    }
    input.finish();
    if (package.parts.empty()) serde::invalid();
    return package;
} catch (const std::runtime_error& error) {
    throw std::runtime_error("Cannot read CM93 package " + path.string() + " (" + error.what() + ')');
}

} // namespace chart::cm93
