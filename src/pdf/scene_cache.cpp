/*
  Copyright (c) 2026 Mikhail Grushinskiy
*/

#include "platform/files.hpp"
#include "pdf/scene_cache.hpp"

#include <openssl/evp.h>
#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <cerrno>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <system_error>
#include <type_traits>

namespace fs = std::filesystem;

namespace chart {
namespace {

constexpr std::array<char, 8> magic{'C', 'H', 'A', 'R', 'T', '2', '\0', '\x09'};
using Checksum = std::array<unsigned char, 32>;
using Counts = std::array<std::uint64_t, 4>;
constexpr std::uint64_t max_cache_bytes = 512ULL * 1024 * 1024;
constexpr std::uint64_t header_bytes = magic.size() + sizeof(ChartBounds) + sizeof(EncOrigin) + sizeof(Counts);
constexpr std::uint64_t minimum_feature_bytes = sizeof(ChartBounds) + sizeof(float) + sizeof(std::uint8_t) +
    5 * sizeof(std::uint32_t);
static_assert(std::endian::native == std::endian::little);
static_assert(std::numeric_limits<float>::is_iec559 && sizeof(float) == 4);
static_assert(sizeof(ChartBounds) == 16 && sizeof(ChartVertex) == 24 && sizeof(SymbolInstance) == 144);
static_assert(std::numeric_limits<double>::is_iec559 && sizeof(EncOrigin) == 16);

class Digest {
public:
    Digest() : context_(EVP_MD_CTX_new(), EVP_MD_CTX_free) {
        if (!context_ || EVP_DigestInit_ex(context_.get(), EVP_sha256(), nullptr) != 1) {
            throw std::runtime_error("cannot initialize SHA-256");
        }
    }

    void append(const void* bytes, std::size_t size) {
        if (EVP_DigestUpdate(context_.get(), bytes, size) != 1) {
            throw std::runtime_error("cannot update SHA-256");
        }
    }

    void append(std::string_view text) {
        const auto size = static_cast<std::uint64_t>(text.size());
        append(&size, sizeof(size));
        append(text.data(), text.size());
    }

    Checksum finish() {
        Checksum bytes{};
        unsigned size{};
        if (EVP_DigestFinal_ex(context_.get(), bytes.data(), &size) != 1 || size != bytes.size()) {
            throw std::runtime_error("cannot finalize SHA-256");
        }
        return bytes;
    }

private:
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_;
};

std::string hex_digest(const Checksum& bytes) {
    constexpr std::string_view hex = "0123456789abcdef";
    std::string key;
    key.reserve(bytes.size() * 2);
    for (const auto b : bytes) {
        key.push_back(hex[b >> 4U]);
        key.push_back(hex[b & 0x0fU]);
    }
    return key;
}

Checksum scene_checksum(const RenderScene& scene) {
    Digest digest;
    digest.append(&scene.bounds, sizeof(scene.bounds));
    digest.append(&scene.origin, sizeof(scene.origin));
    const auto append = [&digest]<typename T>(const std::vector<T>& values) {
        const auto count = static_cast<std::uint64_t>(values.size());
        digest.append(&count, sizeof(count));
        if (count) {
            digest.append(values.data(), sizeof(T) * count);
        }
    };
    append(scene.triangles);
    append(scene.lines);
    append(scene.symbols);
    const auto feature_count = static_cast<std::uint64_t>(scene.features.size());
    digest.append(&feature_count, sizeof(feature_count));
    for (const auto& feature : scene.features) {
        digest.append(&feature.bounds, sizeof(feature.bounds));
        digest.append(&feature.max_scale, sizeof(feature.max_scale));
        digest.append(&feature.dimension, sizeof(feature.dimension));
        digest.append(feature.acronym);
        digest.append(feature.name);
        digest.append(feature.source_cell);
        digest.append(feature.attributes);
        append(feature.geometry);
    }
    return digest.finish();
}

bool is_cell_record(const fs::path& file, const fs::path& stem) {
    const auto extension = file.extension().string();
    return file.stem() == stem && extension.size() == 4 &&
           std::all_of(extension.begin() + 1, extension.end(), [](char c) { return c >= '0' && c <= '9'; });
}

template <typename T>
void write(std::ostream& out, const T* values, std::size_t count = 1) {
    static_assert(std::is_trivially_copyable_v<T>);
    if (count != 0) {
        out.write(reinterpret_cast<const char*>(values), static_cast<std::streamsize>(sizeof(T) * count));
    }
}

template <typename T>
bool read(std::istream& in, T* values, std::size_t count = 1) {
    static_assert(std::is_trivially_copyable_v<T>);
    return count == 0 || static_cast<bool>(in.read(reinterpret_cast<char*>(values),
                                                    static_cast<std::streamsize>(sizeof(T) * count)));
}

bool valid_bounds(const ChartBounds& bounds) {
    return std::isfinite(bounds.min_x) && std::isfinite(bounds.min_y) &&
           std::isfinite(bounds.max_x) && std::isfinite(bounds.max_y) &&
           bounds.max_x > bounds.min_x && bounds.max_y > bounds.min_y;
}

bool valid_origin(const EncOrigin& origin) {
    return std::abs(origin.longitude) <= 180 && std::abs(origin.latitude) <= 90;
}

bool valid_feature(const FeatureInfo& feature) {
    const auto& bounds = feature.bounds;
    return std::isfinite(bounds.min_x) && std::isfinite(bounds.min_y) &&
        std::isfinite(bounds.max_x) && std::isfinite(bounds.max_y) &&
        bounds.min_x <= bounds.max_x && bounds.min_y <= bounds.max_y &&
        std::isfinite(feature.max_scale) && feature.max_scale >= 0 && feature.dimension <= 2 &&
        !feature.acronym.empty() && !feature.geometry.empty();
}

std::optional<std::uint64_t> minimum_scene_byte_count(const Counts& counts) {
    constexpr std::array<std::uint64_t, 4> strides{
        sizeof(ChartVertex), sizeof(ChartVertex), sizeof(SymbolInstance), minimum_feature_bytes};
    if (counts[0] % 3 != 0 || counts[1] % 2 != 0 || counts[3] > max_cache_bytes / sizeof(FeatureInfo)) {
        return std::nullopt;
    }
    auto size = header_bytes + sizeof(Checksum);
    for (std::size_t i = 0; i < counts.size(); ++i) {
        if (counts[i] > (max_cache_bytes - size) / strides[i]) {
            return std::nullopt;
        }
        size += counts[i] * strides[i];
    }
    return size;
}

template <typename Bytes>
bool read_sized(std::istream& in, Bytes& data, std::uint64_t& payload_remaining) {
    std::uint32_t count{};
    if (!read(in, &count) || count > payload_remaining) {
        return false;
    }
    data.resize(count);
    payload_remaining -= count;
    return read(in, data.data(), data.size());
}

bool read_feature(std::istream& in, FeatureInfo& feature, std::uint64_t& payload_remaining) {
    return read(in, &feature.bounds) && read(in, &feature.max_scale) && read(in, &feature.dimension) &&
        read_sized(in, feature.acronym, payload_remaining) && read_sized(in, feature.name, payload_remaining) &&
        read_sized(in, feature.source_cell, payload_remaining) && read_sized(in, feature.attributes, payload_remaining) &&
        read_sized(in, feature.geometry, payload_remaining) && valid_feature(feature);
}

template <typename Bytes>
void write_sized(std::ostream& out, const Bytes& data) {
    const auto count = static_cast<std::uint32_t>(data.size());
    write(out, &count);
    write(out, data.data(), data.size());
}

void write_feature(std::ostream& out, const FeatureInfo& feature) {
    write(out, &feature.bounds);
    write(out, &feature.max_scale);
    write(out, &feature.dimension);
    write_sized(out, feature.acronym);
    write_sized(out, feature.name);
    write_sized(out, feature.source_cell);
    write_sized(out, feature.attributes);
    write_sized(out, feature.geometry);
}

void hash_cell(Digest& digest, const fs::path& cell) {
    std::vector<fs::path> records;
    const auto directory = cell.has_parent_path() ? cell.parent_path() : fs::path{"."};
    const auto stem = cell.stem();
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (is_cell_record(entry.path(), stem) && entry.is_regular_file()) {
            records.push_back(entry.path());
        }
    }
    std::sort(records.begin(), records.end());
    if (records.empty() || records.front().filename() != cell.filename()) {
        throw std::runtime_error("cannot locate S-57 base cell " + cell.string());
    }

    const auto record_count = static_cast<std::uint64_t>(records.size());
    digest.append(&record_count, sizeof(record_count));
    std::array<char, 64 * 1024> buffer{};
    for (const auto& record : records) {
        digest.append(record.filename().string());
        const auto size = static_cast<std::uint64_t>(fs::file_size(record));
        digest.append(&size, sizeof(size));
        std::ifstream file(record, std::ios::binary);
        std::uint64_t read_bytes{};
        while (file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())) || file.gcount() > 0) {
            const auto count = static_cast<std::size_t>(file.gcount());
            digest.append(buffer.data(), count);
            read_bytes += count;
        }
        if (!file.eof() || file.bad() || size != read_bytes) {
            throw std::runtime_error("S-57 record changed or could not be read: " + record.string());
        }
    }
}

} // namespace

std::string scene_cache_key(std::span<const fs::path> cells, std::string_view portrayal_version) {
    Digest digest;
    digest.append(magic.data(), magic.size());
    digest.append(portrayal_version);
    const auto cell_count = static_cast<std::uint64_t>(cells.size());
    digest.append(&cell_count, sizeof(cell_count));
    for (const auto& cell : cells) {
        hash_cell(digest, cell);
    }
    return hex_digest(digest.finish());
}

std::optional<RenderScene> read_scene_cache(const fs::path& file) {
    std::error_code error;
    const auto bytes = fs::file_size(file, error);
    if (error || bytes < header_bytes + sizeof(Checksum) || bytes > max_cache_bytes) {
        return std::nullopt;
    }
    std::ifstream in(file, std::ios::binary);
    std::array<char, magic.size()> signature{};
    Counts counts{};
    RenderScene scene;
    if (!read(in, signature.data(), signature.size()) || signature != magic ||
        !read(in, &scene.bounds) || !valid_bounds(scene.bounds) ||
        !read(in, &scene.origin) || !valid_origin(scene.origin) || !read(in, counts.data(), counts.size())) {
        return std::nullopt;
    }
    const auto minimum_bytes = minimum_scene_byte_count(counts);
    if (!minimum_bytes || *minimum_bytes > bytes) {
        return std::nullopt;
    }

    scene.triangles.resize(counts[0]);
    scene.lines.resize(counts[1]);
    scene.symbols.resize(counts[2]);
    if (!read(in, scene.triangles.data(), scene.triangles.size()) || !read(in, scene.lines.data(), scene.lines.size()) ||
        !read(in, scene.symbols.data(), scene.symbols.size())) {
        return std::nullopt;
    }
    auto payload_remaining = bytes - *minimum_bytes;
    for (std::uint64_t i = 0; i < counts[3]; ++i) {
        FeatureInfo feature;
        if (!read_feature(in, feature, payload_remaining)) {
            return std::nullopt;
        }
        scene.features.push_back(std::move(feature));
    }
    Checksum checksum{};
    if (payload_remaining != 0 || !read(in, &checksum) ||
        in.peek() != std::char_traits<char>::eof() || checksum != scene_checksum(scene)) {
        return std::nullopt;
    }
    return scene;
}

void write_scene_cache(const fs::path& file, const RenderScene& scene) {
    const Counts counts{scene.triangles.size(), scene.lines.size(), scene.symbols.size(), scene.features.size()};
    const auto minimum_bytes = minimum_scene_byte_count(counts);
    if (!valid_bounds(scene.bounds) || !valid_origin(scene.origin) || !minimum_bytes) {
        throw std::runtime_error("chart scene exceeds its cache format limits");
    }
    auto remaining = max_cache_bytes - *minimum_bytes;
    for (const auto& feature : scene.features) {
        const auto payload = feature.acronym.size() + feature.name.size() + feature.source_cell.size() +
            feature.attributes.size() + feature.geometry.size();
        if (!valid_feature(feature) || payload > remaining) {
            throw std::runtime_error("chart feature data exceeds its cache format limits");
        }
        remaining -= payload;
    }

    fs::create_directories(file.parent_path());
    auto temporary_name = file.string() + ".XXXXXX";
    const int descriptor = chart::platform::mkstemp(temporary_name.data());
    if (descriptor < 0) {
        throw std::system_error(errno, std::generic_category(), "creating scene cache");
    }
    chart::platform::close(descriptor);
    const fs::path temporary{temporary_name};
    try {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        out.exceptions(std::ios::badbit | std::ios::failbit);
        write(out, magic.data(), magic.size());
        write(out, &scene.bounds);
        write(out, &scene.origin);
        write(out, counts.data(), counts.size());
        write(out, scene.triangles.data(), scene.triangles.size());
        write(out, scene.lines.data(), scene.lines.size());
        write(out, scene.symbols.data(), scene.symbols.size());
        for (const auto& feature : scene.features) {
            write_feature(out, feature);
        }
        const auto checksum = scene_checksum(scene);
        write(out, &checksum);
        out.close();
        fs::rename(temporary, file);
    } catch (...) {
        std::error_code ignored;
        fs::remove(temporary, ignored);
        throw;
    }
}

} // namespace chart
